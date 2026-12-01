#ifndef DM_GFX_VK_REPLAY_NEED_H
#define DM_GFX_VK_REPLAY_NEED_H
#include <stdint.h>

// Adapted from upstream #516: request prime cores for expensive source replay,
// and release only after sustained light work. An unsuccessful affinity change
// must not change the recorded ownership. A long observation gap is not dwell.
// Upstream #656: a rapid successful re-pin suggests the prime cores themselves
// reduced replay cost. Back off release, retaining our continuous-dwell rule.
typedef struct {
    int pinned;
    int64_t low_since, last, off_at, hold_ns, off_limit_ns;
} dm_replay_need_state;
static inline int dm_replay_need_step(dm_replay_need_state *s, int64_t now, int64_t mean) {
    if (!s->hold_ns) s->hold_ns = 20000000000ll;
    if (!s->off_limit_ns) s->off_limit_ns = 6000000ll;
    if (now < s->last) s->off_at = 0;
    if (!s->last || now < s->last || now - s->last > 5000000000ll) s->low_since = 0;
    s->last = now;
    if (!s->pinned) return mean > 9000000ll ? 1 : 0;
    if (mean <= 0 || mean >= s->off_limit_ns) { s->low_since = 0; return 0; }
    if (!s->low_since) s->low_since = now;
    return now - s->low_since >= s->hold_ns ? -1 : 0;
}
static inline void dm_replay_need_commit(dm_replay_need_state *s, int action) {
    if (action > 0 && !s->pinned && s->off_at && s->last >= s->off_at &&
        s->last - s->off_at < 60000000000ll) {
        s->hold_ns *= 2;
        if (s->hold_ns > 300000000000ll) s->hold_ns = 300000000000ll;
        s->off_limit_ns = s->off_limit_ns * 4 / 5;
        if (s->off_limit_ns < 3000000ll) s->off_limit_ns = 3000000ll;
    }
    if (action < 0 && s->pinned) s->off_at = s->last;
    s->pinned = action > 0;
    s->low_since = 0;
}
#endif
