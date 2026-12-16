#pragma once
#include <stdint.h>
#include <strings.h>
#include <string.h>

// Keep the initial work flowing during CPU replay, including the cut
// ahead of BOTW's long terrain pass. Amortize later queue submissions on
// Xclipse. Leave custom cut thresholds, disabled cuts and other GPUs alone.
static inline int vk_replay_tail_draws(int draws, int radv, unsigned vendor,
                                       const char *game, const char *opt) {
    if (draws!=128 || !radv || vendor!=0x144d || !game ||
        strcasecmp(game,"01007EF00011E000") || (opt && !strcmp(opt,"0"))) return draws;
    return 384;
}
static inline int vk_replay_draw_limit(int draws,int tail,int cuts,int pass_split) {
    return cuts>=3 && !pass_split ? tail : draws;
}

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
