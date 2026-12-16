// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2025 lsfg-vk
// SPDX-License-Identifier: GPL-3.0-or-later

// Ported to C for Banana Native from Eden's src/video_core/renderer_vulkan/present/frame_gen_pacer.cpp: how many frames to generate for each game frame. With a fixed
// multiplier, multiplier - 1 once the game's frame rate is steady; with a target rate, as many as hold that output rate, probing one more at a time and rolling a step back
// when it lowers the game's own rate. Times are seconds on CLOCK_MONOTONIC (0 = unset)
//
// The floor (min_base, DM_LSFG_MIN_FPS) is the game's own rate: the generation's work must not push it under the floor. A decoupled game (its speed follows its
// measured rate) is judged by the floor alone; a game held by a limiter (every game here) also needs the reference (unloaded_base_rate, the rate without the
// generation) to say that the generation is the cause.
//
// Fixed multipliers never back off to protect the base rate. The target-rate
// policy below is inherited and is not part of fixed generation.
#include "lsfg.h"
#include <math.h>
#include <string.h>

#define INTERVAL_SMOOTHING 0.25f
#define MINIMUM_BASE_RATE 10.0f
#define BURST_CADENCE_RATIO 3.0f
#define BURST_TARGET_RATIO 2.0f
#define PROBE_THROUGHPUT_TOLERANCE 0.95f
#define PROBE_BASE_COLLAPSE_RATIO 0.70f
#define PROBE_MARGINAL_GAIN 1.15f
#define TARGET_SATISFIED_RATIO 0.95f
#define UNLOADED_BASE_RETENTION 0.75f
#define CREDIT_EPSILON 1.0e-4f
#define MAX_PROBE_FAILURES 4u
#define STABILIZATION_DURATION 1.0
#define FIXED_REWARM_INTERVALS 3u
#define PROBE_DURATION 1.0
#define DEFICIT_DURATION 1.0
#define PROBE_STEP_DELAY 0.25
#define BASE_DEFICIT_DURATION 0.5
#define BASE_RECOVERY_DURATION 0.5

static double probe_backoff(uint32_t failures) { return failures == 1 ? 5 : failures == 2 ? 15 : failures == 3 ? 30 : 60; }
static size_t zmin(size_t a, size_t b) { return a < b ? a : b; }
static float fmin_(float a, float b) { return a < b ? a : b; }

void lsfg_pacer_reset(lsfg_pacer *p) { memset(p, 0, sizeof *p); }
// Intentional hold is not an active cadence sample. Keep the remaining
// cooldown and prior unloaded-rate evidence, but discard interval/probe credit.
void lsfg_pacer_resume(lsfg_pacer *p, double now) {
    if (!p->last_frame) return;
    double previous = p->last_frame;
    double delay = now > previous ? now - previous : 0;
    if (p->next_probe > previous) p->next_probe += delay;
    else p->next_probe = 0;
    if (p->stable_until > previous) p->stable_until += delay;
    else p->stable_until = 0;
    if (p->probe_until) {
        p->limit = p->probe_previous_limit;
        p->probe_until = 0;
        if (p->next_probe < now + PROBE_STEP_DELAY) p->next_probe = now + PROBE_STEP_DELAY;
    }
    p->last_frame = 0;
    if (p->fixed_rewarm) p->fixed_rewarm = FIXED_REWARM_INTERVALS;
    p->smoothed_interval = p->output_credit = 0;
    p->issued = 0;
    p->deficit_since = p->below_since = 0;
    p->base_deficit_since = p->base_healthy_since = 0;
}


static void stabilize(lsfg_pacer *p, double now) {
    // Interrupted cadence cannot prove the tentative higher generation
    // limit is profitable. Restore the last accepted limit before rewarming.
    if (p->probe_until) {
        p->limit = p->probe_previous_limit;
        if (p->next_probe < now + PROBE_STEP_DELAY) p->next_probe = now + PROBE_STEP_DELAY;
    }
    p->fixed_rewarm = 0; p->fixed_rewarm_interval = 0;
    p->stable_until = now + STABILIZATION_DURATION; p->probe_until = 0; p->deficit_since = 0;
    p->smoothed_interval = 0; p->output_credit = 0;
    p->base_deficit_since = p->base_healthy_since = 0;
}
static void defer_evaluations(lsfg_pacer *p, double amount) {
    if (p->stable_until) p->stable_until += amount;
    if (p->probe_until) p->probe_until += amount;
    if (p->next_probe) p->next_probe += amount;
    p->deficit_since = 0;
    p->base_deficit_since = p->base_healthy_since = 0;
}

static void update_limit(lsfg_pacer *p, double now, float base_rate, float target_rate, size_t ceiling) {
    p->limit = zmin(p->limit, ceiling);
    if (p->probe_until) {
        if (now < p->probe_until) return;
        p->probe_until = 0; p->output_credit = 0;
        float previous_output = fmin_(target_rate, p->probe_base_rate * (float)(p->probe_previous_limit + 1));
        float current_output = fmin_(target_rate, base_rate * (float)(p->limit + 1));
        int throughput_regressed = current_output < previous_output * PROBE_THROUGHPUT_TOLERANCE;
        int collapsed_for_marginal_gain = base_rate < p->probe_base_rate * PROBE_BASE_COLLAPSE_RATIO && current_output < previous_output * PROBE_MARGINAL_GAIN;
        // A base slowed by the generation's own GPU work is a loss where the game locks to 60 / 30 (or would run slower). A decoupled game keeps its speed at any
        // rate and uses the whole GPU, so any generation slows it: there the probe is kept while the game stays at min_base or more (DM_LSFG_MIN_FPS) (its controls
        // answer at the base rate) and shows more frames (the two checks above)
        int emulation_slowed = p->decoupled ? base_rate < p->min_base
                                            : p->unloaded_base_rate > 0 && base_rate < p->unloaded_base_rate * UNLOADED_BASE_RETENTION;
        if (throughput_regressed || collapsed_for_marginal_gain || emulation_slowed) {
            p->limit = p->probe_previous_limit;
            p->probe_failures = p->probe_failures + 1 < MAX_PROBE_FAILURES ? p->probe_failures + 1 : MAX_PROBE_FAILURES;
            p->next_probe = now + probe_backoff(p->probe_failures);
            p->deficit_since = 0;
            return;
        }
        p->probe_failures = 0;
        p->next_probe = now + PROBE_STEP_DELAY;
    }
    // Decoupled: a scene that grows heavier after a probe was kept (a menu at 60 fps, then the level) can push the base under the floor with the generations in place;
    // probes only ever add, so a generation is taken back once the base stayed under it for DEFICIT_DURATION, and the next probe waits as after a failed one
    if (p->decoupled && p->limit > 0 && base_rate < p->min_base) {
        if (!p->below_since) p->below_since = now;
        else if (now - p->below_since >= DEFICIT_DURATION) {
            p->limit--; p->below_since = 0; p->deficit_since = 0; p->output_credit = 0;
            p->probe_failures = p->probe_failures + 1 < MAX_PROBE_FAILURES ? p->probe_failures + 1 : MAX_PROBE_FAILURES;
            p->next_probe = now + probe_backoff(p->probe_failures);
        }
        return;
    }
    p->below_since = 0;
    float requested = p->fixed_base > 0 ? (float)p->fixed_base : base_rate;
    if (requested * (float)(p->limit + 1) >= target_rate * TARGET_SATISFIED_RATIO || p->limit >= ceiling) { p->deficit_since = 0; return; }
    if (!p->deficit_since) { p->deficit_since = now; return; }
    if (now - p->deficit_since < DEFICIT_DURATION) return;
    if (p->next_probe && now < p->next_probe) return;
    p->probe_previous_limit = p->limit; p->probe_base_rate = base_rate;
    p->limit++;
    p->probe_until = now + PROBE_DURATION; p->deficit_since = 0; p->output_credit = 0;
}

lsfg_plan lsfg_pacer_plan(lsfg_pacer *p, size_t capacity, int multiplier, int target_rate, double now) {
    lsfg_plan none = {0, 0};
    if (multiplier < 2) multiplier = 2;
    if (multiplier > 4) multiplier = 4;
    size_t max_gen = target_rate ? 3 : (size_t)(multiplier - 1);   // Settings::FrameGenMaxGenerations
    size_t ceiling = zmin(capacity, max_gen);
    if (!ceiling) { lsfg_pacer_reset(p); return none; }
    size_t previous_generations = p->issued; p->issued = 0;
    if (!p->last_frame) { p->last_frame = now; return none; }
    float interval = (float)(now - p->last_frame);
    p->last_frame = now;
    if (!(interval > 0) || !isfinite(interval)) { stabilize(p, now); return none; }
    // Fixed rewarm evidence is not an adaptive throughput-probe window.
    if (target_rate && p->fixed_rewarm) stabilize(p, now);
    float target = (float)target_rate;
    if (p->fixed_rewarm && p->fixed_rewarm_interval > 0 &&
            interval < p->fixed_rewarm_interval / BURST_CADENCE_RATIO) {
        p->fixed_rewarm = FIXED_REWARM_INTERVALS;
        p->output_credit = 0;
        return none;
    }
    if (p->smoothed_interval > 0) {
        float burst = BURST_CADENCE_RATIO / p->smoothed_interval;
        if (target > 0 && target * BURST_TARGET_RATIO > burst) burst = target * BURST_TARGET_RATIO;
        if (1.0f / interval > burst) {
            defer_evaluations(p, interval); p->output_credit = 0;
            if (p->fixed_rewarm) p->fixed_rewarm = FIXED_REWARM_INTERVALS;
            return none;
        }
    }
    // A fixed source can miss a whole game tick well below the absolute
    // 100 ms cutoff. Do not interpolate across that gap or let the stale
    // alpha slot bias the next pair. Track slower sustained rates too:
    // a real change of cadence must not veto a fixed multiplier forever.
    if (!target_rate && !p->mode_target && p->fixed_base > 0 &&
        p->smoothed_interval > 0 && interval <= 1.0f / MINIMUM_BASE_RATE) {
        float nominal = 1.0f / p->fixed_base;
        float reference = p->smoothed_interval > nominal ? p->smoothed_interval : nominal;
        // Allow 10% arrival jitter around two intervals, including
        // 60->40 and 30->20 fps transitions that are still usable pairs.
        if (interval >= 1.8f * reference) {
            p->smoothed_interval += (interval - p->smoothed_interval) * INTERVAL_SMOOTHING;
            p->fixed_rewarm_interval = reference;
            p->fixed_rewarm = FIXED_REWARM_INTERVALS;
            p->output_credit = 0;
            return none;
        }
    }
    if (interval > 1.0f / MINIMUM_BASE_RATE) {
        float reference = p->fixed_rewarm_interval > 0 ? p->fixed_rewarm_interval : p->smoothed_interval;
        if (!(reference > 0) && p->fixed_base > 0) reference = 1.0f / p->fixed_base;
        stabilize(p, now);
        // A fixed count needs valid chronological alpha history, not an
        // additional one-second adaptive evaluation window after a hitch.
        if (!target_rate && !p->mode_target && reference > 0) {
            p->stable_until = 0;
            p->fixed_rewarm = FIXED_REWARM_INTERVALS;
            p->fixed_rewarm_interval = reference;
        }
        return none;
    }
    p->smoothed_interval = p->smoothed_interval > 0 ? p->smoothed_interval + (interval - p->smoothed_interval) * INTERVAL_SMOOTHING : interval;
    if (!previous_generations) {
        float measured = 1.0f / p->smoothed_interval;
        // A rate under the floor is the generation's own doing: the reference (what the game does without the generation) stays where it was, or the
        // guard would release itself exactly when it is needed (the reference follows the game down and the generation starts again)
        if (p->min_base <= 0 || measured >= p->min_base)
            p->unloaded_base_rate = p->unloaded_base_rate > 0 ? p->unloaded_base_rate + (measured - p->unloaded_base_rate) * INTERVAL_SMOOTHING : measured;
    }
    if (p->stable_until) {
        if (now < p->stable_until) return none;
        p->stable_until = 0;
    }
    // A change of the mode (the multiplier to a target rate, or back) starts the plan afresh: the limit the multiplier mode left behind is not the target
    // mode's limit, and it would keep generating past the target (the drawer's live switch changes it while the game runs)
    if (p->mode_target != target_rate) {
        p->mode_target = target_rate;
        p->limit = 0; p->output_credit = 0; p->deficit_since = 0; p->probe_failures = 0; p->next_probe = 0; p->below_since = 0;
    }
    if (!target_rate) {
        // Fixed generation is an explicit count, not a base-rate controller.
        // Discard stale adaptive/floor state even after a rejected output.
        p->base_blocked = 0;
        p->base_deficit_since = p->base_healthy_since = p->below_since = 0;
        p->next_probe = p->probe_until = p->deficit_since = 0;
        p->probe_failures = 0;
        p->limit = ceiling;
        p->output_credit = 0;
        // Warm permits alpha seeding only; no generated image until the
        // third consecutive admissible interval. The graph independently
        // checks its actual submitted history before reading beta.
        if (p->fixed_rewarm && --p->fixed_rewarm)
            return (lsfg_plan){0, 1};
        p->fixed_rewarm_interval = 0;
        p->issued = ceiling;
        return (lsfg_plan){ceiling, 1};
    }
    // An explicit game target is a throughput contract, not the FG output
    // target. Low base rate is not demand for more optional work. Suppress
    // optional work after sustained deficit, or immediately if nothing was
    // generated in the preceding interval. Recover on stable source cadence.
    if (p->fixed_base > 0 && p->min_base > 0) {
        float base = 1.0f / p->smoothed_interval;
        if (base < p->min_base) {
            p->base_healthy_since = 0;
            if (!p->base_deficit_since) p->base_deficit_since = now;
            if (!previous_generations || now - p->base_deficit_since >= BASE_DEFICIT_DURATION) {
                if (!p->base_blocked) {
                    p->base_blocked = 1;
                    p->output_credit = 0;
                    if (target_rate) {
                        p->limit = 0;
                        p->probe_until = p->next_probe = p->deficit_since = 0;
                    }
                }
                return none;
            }
        } else {
            p->base_deficit_since = 0;
            if (p->base_blocked) {
                if (!p->base_healthy_since) p->base_healthy_since = now;
                if (now - p->base_healthy_since < BASE_RECOVERY_DURATION) return none;
                p->base_blocked = 0;
                p->base_healthy_since = 0;
            }
        }
    }
    update_limit(p, now, 1.0f / p->smoothed_interval, target, ceiling);
    size_t allowed = zmin(p->limit, ceiling);
    float desired_outputs = (p->fixed_base > 0 ? 1.0f / p->fixed_base : p->smoothed_interval) * target;
    if (!allowed || desired_outputs <= 1.0f) { p->output_credit = 0; return none; }
    p->output_credit += desired_outputs;
    size_t outputs = (size_t)floorf(p->output_credit + CREDIT_EPSILON); if (outputs < 1) outputs = 1;
    size_t generations = zmin(outputs - 1, allowed);
    p->output_credit -= (float)(generations + 1);
    if (p->output_credit < 0) p->output_credit = 0;
    else if (generations == allowed && p->output_credit >= 1.0f) p->output_credit = fmodf(p->output_credit, 1.0f);
    p->issued = generations;
    return (lsfg_plan){generations, 1};
}
