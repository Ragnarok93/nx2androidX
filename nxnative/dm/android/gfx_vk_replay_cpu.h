#pragma once
#include <stdint.h>

// Serialized replay owner: sum CPU execution intervals, not wall time.
// Invalid/partial source evidence stays unknown until the next boundary.
typedef struct {uint64_t epoch,ns;int seen,invalid;} vk_replay_cpu;
static inline void vk_replay_cpu_add(vk_replay_cpu *c,uint64_t begin_epoch,
        uint64_t end_epoch,int64_t begin_ns,int64_t end_ns) {
    if(!c->seen){c->epoch=begin_epoch;c->seen=1;}
    if(c->invalid||c->epoch!=begin_epoch||begin_epoch!=end_epoch||
        (begin_epoch&1u)||begin_ns<0||end_ns<begin_ns){c->invalid=1;return;}
    uint64_t delta=(uint64_t)(end_ns-begin_ns);
    if(delta>UINT64_MAX-c->ns){c->invalid=1;return;}
    c->ns+=delta;
}
static inline int vk_replay_cpu_take(vk_replay_cpu *c,uint64_t epoch,uint64_t *ns) {
    int known=c->seen&&!c->invalid&&c->epoch==epoch&&!(epoch&1u);
    *ns=known?c->ns:0;
    *c=(vk_replay_cpu){0};
    return known;
}
