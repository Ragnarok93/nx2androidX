#pragma once
#include <stdint.h>
#include <stdio.h>
#include "dm_display_info.h"

// Presentation-engine timing belongs to this swapchain. Android ARR describes
// display capability and can be discrete. Neither a mode list nor frame jitter
// proves that this window currently receives variable refresh.
enum { DM_PACING_AUTO, DM_PACING_FLEXIBLE, DM_PACING_FIXED };
enum { DM_REFRESH_UNKNOWN, DM_REFRESH_FIXED, DM_REFRESH_VARIABLE };
typedef struct {
    dm_display_info info;
    uint64_t google_ns, ext_ns, next_query, expires;
    int timing, preference, flexible;
} dm_display_mode;

static inline int dm_display_interval_valid(uint64_t ns) {
    return ns > UINT64_C(1000000) && ns <= UINT64_C(1000000000);
}
static inline int dm_display_timing_kind(uint64_t duration, uint64_t interval) {
    if (!dm_display_interval_valid(duration)) return DM_REFRESH_UNKNOWN;
    if (interval == UINT64_MAX) return DM_REFRESH_VARIABLE;
    return interval == duration ? DM_REFRESH_FIXED : DM_REFRESH_UNKNOWN;
}
static inline void dm_display_observe(dm_display_mode *m, uint64_t now,
                                      uint64_t duration, uint64_t interval, int retry) {
    m->timing = dm_display_timing_kind(duration, interval);
    m->ext_ns = m->timing != DM_REFRESH_UNKNOWN ? duration : 0;
    // Some WSI implementations need one accepted frame before they can
    // report timing. Bound retries and expire evidence during a stall.
    m->next_query = now + (retry ? UINT64_C(100000000) : UINT64_C(500000000));
    m->expires = now + UINT64_C(1500000000);
}
static inline uint64_t dm_display_refresh(const dm_display_mode *m) {
    if (m->ext_ns) return m->ext_ns;
    uint64_t mode = m->info.valid && dm_display_interval_valid(m->info.refresh_ns) ?
                    m->info.refresh_ns : 0;
    // AOSP Surface::getDisplayRefreshCycleDuration uses getDisplayStats(nullptr).
    // Its pacesetter can still be the phone while the window is on a lapdock.
    if (mode && m->info.display_id > 0) return mode;
    return m->google_ns ? m->google_ns : mode;
}
static inline int dm_display_use_flexible(const dm_display_mode *m) {
    return m->preference == DM_PACING_FLEXIBLE ||
           (m->preference == DM_PACING_AUTO && m->timing == DM_REFRESH_VARIABLE);
}
static inline const char *dm_pacing_name(int mode) {
    return mode == DM_PACING_FLEXIBLE ? "Flexible" : mode == DM_PACING_FIXED ? "Fixed" : "Auto";
}
static inline const char *dm_display_status(const dm_display_mode *m) {
    if (m->timing == DM_REFRESH_VARIABLE) return "VRR ON";
    if (m->timing == DM_REFRESH_FIXED) return "VRR OFF";
    return "VRR --";
}
static inline void dm_display_hz_label(const dm_display_mode *m, char *dst, size_t size) {
    uint64_t ns = dm_display_refresh(m);
    const char *label = m->timing == DM_REFRESH_VARIABLE ? "MAX" :
        m->info.valid && !m->ext_ns && (!m->google_ns || m->info.display_id > 0) ? "MODE" : "REF";
    if (ns) snprintf(dst, size, "%s %.1f HZ", label, 1e9 / (double)ns);
    else snprintf(dst, size, "REF -- HZ");
}
