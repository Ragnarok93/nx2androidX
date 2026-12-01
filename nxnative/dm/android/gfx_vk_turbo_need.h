#ifndef DM_GFX_VK_TURBO_NEED_H
#define DM_GFX_VK_TURBO_NEED_H
#include <stdint.h>

// Adapted from zFitness/nx2androidX cb9d38f (#516). The caller owns the
// KGSL state/lock; this policy has no device, environment or pacing side effects.
typedef struct { int64_t since, off_at, hold, limit; } dm_turbo_need_state;
static inline int dm_turbo_need_step(dm_turbo_need_state *s, int on,
                                     int64_t now, int late, int held, int64_t gpu) {
    if (!s->hold) { s->hold = 10000000000ll; s->limit = 11700000ll; }
    if (!on) {
        if (!held && late < 4) return 0;
        if (s->off_at && now - s->off_at < 30000000000ll) {
            s->hold = s->hold * 2 > 300000000000ll ? 300000000000ll : s->hold * 2;
            s->limit = s->limit * 4 / 5 < 6000000ll ? 6000000ll : s->limit * 4 / 5;
        }
        s->since = now;
        return 1;
    }
    if (now - s->since < s->hold || held || late > 0 || gpu <= 0 || gpu >= s->limit) return 1;
    s->off_at = now;
    return 0;
}
#endif
