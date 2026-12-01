#ifndef DM_GFX_VK_REPLAY_NEED_H
#define DM_GFX_VK_REPLAY_NEED_H
#include <stdint.h>

// Adapted from upstream #516: request prime cores for expensive source replay,
// and release only after sustained light work. An unsuccessful affinity change
// must not change the recorded ownership. A long observation gap is not dwell.
typedef struct { int pinned; int64_t low_since, last; } dm_replay_need_state;
static inline int dm_replay_need_step(dm_replay_need_state *s, int64_t now, int64_t mean) {
    if (!s->last || now < s->last || now - s->last > 5000000000ll) s->low_since = 0;
    s->last = now;
    if (!s->pinned) return mean > 9000000ll ? 1 : 0;
    if (mean <= 0 || mean >= 6000000ll) { s->low_since = 0; return 0; }
    if (!s->low_since) s->low_since = now;
    return now - s->low_since >= 20000000000ll ? -1 : 0;
}
static inline void dm_replay_need_commit(dm_replay_need_state *s, int action) {
    s->pinned = action > 0;
    s->low_since = 0;
}
#endif
