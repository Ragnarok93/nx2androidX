#pragma once
#include <stdint.h>
#include <string.h>

// Opt-in RADV output scheduling policy, not a GPU wait or permission to
// drop real frames. Observe generated and real output on the same WSI grid.
static inline int vk_native_fifo_candidate(int enabled, uint64_t source, double period) {
    return enabled && source && period >= 1.0/144.0 && period <= 0.1;
}
typedef enum {
    VK_NATIVE_FIFO_NORMAL,
    VK_NATIVE_FIFO_SUSPECT,
    VK_NATIVE_FIFO_RECOVERY,
    VK_NATIVE_FIFO_REQUALIFY,
} vk_native_fifo_phase;
typedef struct {
    uint32_t first, last;
    uint16_t late_mask, good_mask;
    unsigned count, enabled, active, have_last, retry_round;
    uint64_t recover_until_ns;
    vk_native_fifo_phase phase;
} vk_native_fifo_guard;

static inline void vk_native_fifo_mode(vk_native_fifo_guard *g, int enabled, uint32_t next) {
    if (!!enabled == g->enabled) return;
    memset(g, 0, sizeof *g);
    g->enabled = !!enabled;
    g->first = next;
}

// A new refresh grid invalidates both accumulated evidence and active recovery.
// Reject delayed reports for outputs submitted before the observed transition.
static inline void vk_native_fifo_refresh_epoch(vk_native_fifo_guard *g, uint32_t next) {
    unsigned enabled = g->enabled;
    memset(g, 0, sizeof *g);
    g->enabled = enabled;
    g->first = next;
}

// Recovery is a bounded untimed interval, not a mode change. Probe timed
// presentation again on the same refresh epoch, rejecting stale feedback.
// Increase the recovery interval only after another qualified failure.
static inline int vk_native_fifo_recover(vk_native_fifo_guard *g, uint32_t next, uint64_t now) {
    if (!g->enabled || !g->active) return 0;
    if (!g->recover_until_ns) {
        unsigned round = g->retry_round ? g->retry_round : 1;
        if (round > 4) round = 4;
        uint64_t delay = UINT64_C(250000000) << (round - 1);
        g->recover_until_ns = now > UINT64_MAX - delay ? UINT64_MAX : now + delay;
    }
    if (now < g->recover_until_ns) return 1;
    g->active = 0;
    g->phase = VK_NATIVE_FIFO_REQUALIFY;
    g->recover_until_ns = 0;
    g->first = next;
    g->last = g->have_last = g->count = 0;
    g->late_mask = g->good_mask = 0;
    return 0;
}

static inline int vk_native_fifo_feedback(vk_native_fifo_guard *g, uint32_t id,
        uint64_t desired, uint64_t earliest, uint64_t actual, uint64_t margin, uint64_t refresh) {
    if (!g->enabled || g->active || !desired || !actual || !earliest ||
        earliest > actual || margin > UINT64_C(1000000000) ||
        refresh < 7000000 || refresh > 18000000 ||
        (uint32_t)(id - g->first) >= UINT32_C(0x80000000) ||
        (g->have_last && ((uint32_t)(id - g->last) == 0 ||
                         (uint32_t)(id - g->last) >= UINT32_C(0x80000000)))) return 0;
    g->last = id;
    g->have_last = 1;
    // Evidence that the compositor could not offer the requested slot,
    // despite positive ready margin and an actual display at its earliest.
    // pace_desired requests half a refresh BEFORE the target vsync.
    // An on-time latch therefore has a positive half-period delta plus
    // grid jitter. Classify by the nearest slot, as for display slips.
    int late = earliest > desired && earliest - desired >= refresh &&
        actual - earliest < refresh / 4 && margin >= refresh / 2;
    // A late producer is neither proof of a driver mismatch nor proof of
    // recovery. Require positive ready margin for requalification as well.
    int good = !late && margin >= refresh / 2 && actual >= desired &&
        actual - desired <= refresh && actual - earliest < refresh / 4;
    g->late_mask = (uint16_t)((g->late_mask << 1) | late);
    g->good_mask = (uint16_t)((g->good_mask << 1) | good);
    if (g->count < 16) ++g->count;
    unsigned late_count = (unsigned)__builtin_popcount((unsigned)g->late_mask);
    if (g->count == 16 && late_count >= 12) {
        g->active = 1;
        g->phase = VK_NATIVE_FIFO_RECOVERY;
        g->recover_until_ns = 0;
        if (g->retry_round < 4) ++g->retry_round;
        return 1;
    }
    if (g->phase == VK_NATIVE_FIFO_REQUALIFY) {
        if (g->count == 16 && __builtin_popcount((unsigned)g->good_mask) >= 12) {
            g->phase = VK_NATIVE_FIFO_NORMAL;
            g->retry_round = 0;
        }
    } else {
        g->phase = late_count >= 4 ? VK_NATIVE_FIFO_SUSPECT : VK_NATIVE_FIFO_NORMAL;
    }
    return 0;
}
