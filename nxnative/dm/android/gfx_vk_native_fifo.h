#pragma once
#include <stdint.h>
#include <string.h>

// Opt-in RADV output scheduling policy, not a GPU wait or permission to
// drop real frames. Observe generated and real output on the same WSI grid.
static inline int vk_native_fifo_candidate(int enabled, uint64_t source, double period) {
    return enabled && source && period >= 1.0/144.0 && period <= 0.1;
}
typedef struct {
    uint32_t first, last;
    uint16_t late_mask;
    unsigned count, enabled, active, have_last;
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
    int late = earliest > desired && earliest - desired > refresh / 2 &&
        actual - earliest < refresh / 4 && margin >= refresh / 2;
    g->late_mask = (uint16_t)((g->late_mask << 1) | late);
    if (g->count < 16) ++g->count;
    if (g->count == 16 && __builtin_popcount((unsigned)g->late_mask) >= 12) {
        g->active = 1;
        return 1;
    }
    return 0;
}
