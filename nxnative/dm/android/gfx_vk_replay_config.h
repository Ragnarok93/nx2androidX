#pragma once
#include <stdint.h>

typedef struct {
    uint64_t epoch;
    unsigned remaining;
} vk_replay_config_refresh;

// The epoch applies DM_CTL edits at the next submission. A periodic
// refresh catches direct environment changes from other runtime code.
static inline int vk_replay_config_needs_refresh(vk_replay_config_refresh *refresh,
                                                 uint64_t epoch) {
    if (refresh->remaining && refresh->epoch == epoch) {
        refresh->remaining--;
        return 0;
    }
    refresh->epoch = epoch;
    refresh->remaining = 63;
    return 1;
}
