#pragma once
#include <stdint.h>

// Adapted from shirai91/nx2android 1cb6235d98c4 (MIT; upstream notices in
// NOTICE.md). Consume only a spare display slot, never omit a real output.
typedef struct {
    uint64_t period, refresh, slips, min_slack;
    unsigned hold, samples, pending, since_step;
} vk_pace_pull;

static inline uint64_t vk_pace_pull_in(vk_pace_pull *p, uint64_t previous,
        uint64_t target, uint64_t earliest, uint64_t period, uint64_t refresh,
        uint64_t slips, int rebase, uint64_t *ideal) {
    if (!previous || !refresh || p->period != period || p->refresh != refresh || !p->hold) {
        *p = (vk_pace_pull){.period=period, .refresh=refresh, .slips=slips,
            .min_slack=UINT64_MAX, .hold=60};
        return target;
    }
    if (p->since_step && ++p->since_step > 4*p->hold) p->since_step = 0;
    if (rebase || slips != p->slips || target < earliest) {
        if (p->since_step) p->hold = p->hold < 1800 ? 2*p->hold : 3600;
        p->since_step = p->samples = p->pending = 0;
        p->min_slack = UINT64_MAX;
        p->slips = slips;
        return target;
    }
    uint64_t slack = target - earliest;
    if (slack < p->min_slack) p->min_slack = slack;
    if (++p->samples >= p->hold) {
        // A sustained 1.5 refresh margin leaves half a refresh after a pull.
        p->pending = p->min_slack >= refresh + refresh/2 ? 4 : 0;
        p->samples = 0;
        p->min_slack = UINT64_MAX;
    }
    if (p->pending) {
        --p->pending;
        // Preserve chronology, the dependency-aware earliest time and the
        // fractional ideal clock. Equal-refresh output has no spare slot.
        if (target >= previous && target - previous >= 2*refresh &&
                slack >= refresh + refresh/2 && *ideal >= refresh) {
            target -= refresh;
            *ideal -= refresh;
            p->since_step = 1;
            p->samples = p->pending = 0;
            p->min_slack = UINT64_MAX;
        }
    }
    return target;
}
