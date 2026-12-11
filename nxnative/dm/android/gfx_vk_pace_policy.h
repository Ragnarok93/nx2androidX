#pragma once
#include <stdint.h>
#include <string.h>
#include "gfx_vk_pace_pull.h"
static inline int vk_pace_refresh_update(uint64_t *refresh, uint64_t sample) {
    // Reject impossible game-display intervals before arithmetic or publication.
    if (sample <= UINT64_C(1000000) || sample > UINT64_C(1000000000)) return 0;
    uint64_t was=*refresh;
    uint64_t diff=sample>was?sample-was:was-sample;
    if (was && diff < (was+99)/100) return 0;
    *refresh=sample;
    return 1;
}
// A timing query that already consumed a display interval should not be
// repeated on the next output. Amortize an expensive driver call with four
// times its cost in native FIFO recovery, capped at two seconds. Fast
// queries and ordinary driver errors retain the previous retry policy.
static inline uint64_t vk_pace_timing_query_delay(uint64_t elapsed, uint64_t refresh,
                                                  int succeeded) {
    if (refresh < 1000000 || refresh > 50000000) refresh = 16666667;
    if (elapsed < refresh) return succeeded ? 0 : refresh;
    const uint64_t maximum = UINT64_C(2000000000);
    return elapsed >= maximum / 4 ? maximum : elapsed * 4;
}
// Both timing entry points share WSI state. Do not issue the second query
// immediately after the first consumed a display interval, or shorten an
// outstanding cooldown. A fast query error only delays its own retry.
static inline void vk_pace_timing_query_couple(uint64_t elapsed, uint64_t refresh,
        uint64_t deadline, uint64_t *refresh_at, uint64_t *feedback_at) {
    if (!vk_pace_timing_query_delay(elapsed, refresh, 1)) return;
    if (*refresh_at < deadline) *refresh_at = deadline;
    if (*feedback_at < deadline) *feedback_at = deadline;
}
// GOOGLE_display_timing reports past presentation times on the monotonic
// clock. Future/zero values cannot establish display progress.
static inline int vk_pace_feedback_time_valid(uint64_t actual,uint64_t now) {
    return actual && actual <= now;
}
// A mapped output from the current refresh epoch may advance the grid.
// A delayed report still counts as display delivery, not as a new grid.
static inline int vk_pace_anchor_update(uint64_t *anchor,uint32_t first,
        uint32_t id,uint64_t actual,uint64_t now) {
    if ((uint32_t)(id-first)>=UINT32_C(0x80000000) ||
        !vk_pace_feedback_time_valid(actual,now) || actual<=*anchor) return 0;
    *anchor=actual;return 1;
}
// An anchor is useful only while the compositor continues to report its
// grid. Bound by both time and output count (including wrap). A slow game
// may legitimately present once a second; allow four of its periods.
static inline int vk_pace_anchor_fresh(uint64_t anchor,uint64_t now,
        uint32_t anchor_id,uint32_t next_id,uint64_t period_ns) {
    if (!anchor || anchor>now || !period_ns || period_ns>UINT64_C(1000000000)) return 0;
    uint32_t age=next_id-anchor_id;
    uint64_t limit=period_ns*4;
    if (limit<UINT64_C(500000000)) limit=UINT64_C(500000000);
    uint64_t age_limit=limit/period_ns+2;
    if (age_limit<32) age_limit=32;
    if (age_limit>512) age_limit=512;
    return age && age<=age_limit && now-anchor<=limit;
}
static inline uint64_t vk_pace_snap(uint64_t t, uint64_t r, uint64_t a) {
    if (t <= a) return a - (a-t)/r*r;
    return a+(t-a+r-1)/r*r;
}
static inline uint64_t vk_pace_next_grid(uint64_t ideal, uint64_t previous, uint64_t refresh, uint64_t anchor) {
    uint64_t t=ideal>refresh/2?ideal-refresh/2:0;
    uint64_t minimum=previous+refresh/2;
    if (t<minimum) t=minimum;
    return vk_pace_snap(t,refresh,anchor);
}

// A bounded estimate for scheduling only. A completed dependency contributes
// zero. A missing source estimate reserves half a refresh; in-queue optional
// work and the prior output have separate provisional allowances.
static inline uint64_t vk_pace_dependency_ns(uint64_t refresh, uint64_t done,
        uint64_t source_serial, unsigned pending, unsigned submits, uint64_t recent,
        int chain_ready, int chain_pending, int previous_pending) {
    if (refresh < 1000000 || refresh > 50000000) refresh = 16666667;
    uint64_t work = 0;
    if (!chain_ready && (!source_serial || source_serial > done)) {
        uint64_t nominal = recent && recent < 2 * refresh ? recent : recent ? 2 * refresh : refresh / 2;
        // Retirement counts can lag the GPU watermark while CPU-only queries
        // or resets run. Each outstanding submission has a distinct serial,
        // so the serial distance bounds how many can still execute on GPU.
        if (pending && pending <= submits && source_serial && source_serial - done < pending)
            pending = (unsigned)(source_serial - done);
        work = pending && submits && pending <= submits ? nominal * pending / submits : nominal;
    }
    if (chain_pending) work += refresh / 4;
    if (previous_pending) work += refresh / 4;
    return work;
}

typedef enum {
    VK_PACE_UNTIMED,
    VK_PACE_INITIAL,
    VK_PACE_GRID,
    VK_PACE_DEADLINE_REBASE,
    VK_PACE_HORIZON_REBASE,
    VK_PACE_OPTIONAL_REBASE,
    VK_PACE_SOURCE_REBASE
} vk_pace_action;

typedef struct {
    vk_pace_action action;
    uint64_t grid_ns, earliest_ns;
} vk_pace_decision;

// These query pairs cover the output command buffer after earlier queue
// work reaches its final stage. Keep them separate from source dependencies.
enum { VK_PACE_COST_HISTORY = 16, VK_PACE_COMPOSE_PROVISIONAL_NS = 3000000 };
typedef struct { uint32_t words[12]; } vk_pace_cost_key;
typedef struct {
    vk_pace_cost_key key;
    uint64_t ns;
    uint32_t id;
} vk_pace_cost_sample;
typedef struct {
    vk_pace_cost_sample samples[VK_PACE_COST_HISTORY];
    unsigned next;
} vk_pace_cost_history;

static inline void vk_pace_cost_record(vk_pace_cost_history *history, vk_pace_cost_key key,
                                       uint32_t id, uint64_t ns) {
    if (!ns) return;
    history->samples[history->next++ % VK_PACE_COST_HISTORY] =
        (vk_pace_cost_sample){.key=key, .id=id, .ns=ns};
}

static inline uint64_t vk_pace_compose_ns(const vk_pace_cost_history *history,
                                          const vk_pace_cost_key *key, uint32_t next_id,
                                          uint64_t refresh, int *measured) {
    uint64_t highest = 0;
    for (unsigned i = 0; i < VK_PACE_COST_HISTORY; ++i) {
        const vk_pace_cost_sample *sample = &history->samples[i];
        uint32_t age = next_id - sample->id;
        if (age && age <= VK_PACE_COST_HISTORY && sample->ns > highest &&
            !memcmp(&sample->key, key, sizeof *key))
            highest = sample->ns;
    }
    *measured = highest != 0;
    // Use the upper end of comparable samples. More than one refresh of
    // output slack would convert a transient stall into a future WSI delay.
    if (!highest) return VK_PACE_COMPOSE_PROVISIONAL_NS;
    return refresh && highest > refresh ? refresh : highest;
}

// Before LSFG recording, use recent completed generated-output composition
// costs of the same geometry and swapchain. Select the highest matching
// observation across overlay/color paths. Unknown history grants no measured
// cost; unlike the pacing estimate this does not invent provisional work.
static inline uint64_t vk_pace_fg_compose_ns(const vk_pace_cost_history *history,
        const uint32_t geometry[6],uint32_t format,uint32_t transform,uint32_t next_id) {
    uint64_t highest=0;
    for(unsigned i=0;i<VK_PACE_COST_HISTORY;i++) {
        const vk_pace_cost_sample *s=&history->samples[i];
        uint32_t age=next_id-s->id;
        if(!age||age>VK_PACE_COST_HISTORY||!s->ns||(s->key.words[9]&(1u<<6))||
            s->key.words[7]!=format||s->key.words[8]!=transform||
            memcmp(s->key.words,geometry,6*sizeof geometry[0]))continue;
        if(s->ns>highest)highest=s->ns;
    }
    return highest;
}
