#pragma once
#include <stdatomic.h>
#include <stdint.h>
// One cross-thread recovery window. This is an admission lease, not a GPU
// fence or a resource owner. Only quality increases consume it; emergency
// fallbacks and explicit user changes never wait for it.
typedef struct { _Atomic uint64_t until_ns; atomic_uint fg_busy; } dm_quality_recovery;
// Present owner publishes actual in-flight graph work. The timer remains
// an independent minimum quiet interval; an expired lease is not retirement.
static inline void dm_quality_recovery_fg_busy(dm_quality_recovery *p,int busy) {
    atomic_store_explicit(&p->fg_busy,!!busy,memory_order_release);
}
// A tentative LSFG transaction excludes peer probes during preflight
// without consuming a timed lease. The present owner releases it on
// failure or keeps it busy until admitted graph work has retired.
static inline int dm_quality_recovery_fg_begin(dm_quality_recovery *p, uint64_t now) {
    unsigned idle = 0;
    if (!atomic_compare_exchange_strong_explicit(&p->fg_busy,&idle,1,
            memory_order_acq_rel,memory_order_relaxed)) return 0;
    if (atomic_load_explicit(&p->until_ns,memory_order_acquire) <= now) return 1;
    dm_quality_recovery_fg_busy(p,0);
    return 0;
}
static inline int dm_quality_recovery_claim(dm_quality_recovery *p,uint64_t now,unsigned hold_ms) {
    if(!hold_ms||atomic_load_explicit(&p->fg_busy,memory_order_acquire))return 0;
    uint64_t duration=(uint64_t)hold_ms*UINT64_C(1000000);
    uint64_t end=now>UINT64_MAX-duration?UINT64_MAX:now+duration;
    uint64_t prev=atomic_load_explicit(&p->until_ns,memory_order_relaxed);
    if(prev>now || end<=now)return 0;
    if(!atomic_compare_exchange_strong_explicit(&p->until_ns,&prev,end,
        memory_order_acq_rel,memory_order_relaxed))return 0;
    // A concurrently initiated safety reduction may publish busy after
    // our first check. Keep the conservative lease, but refuse the probe.
    return !atomic_load_explicit(&p->fg_busy,memory_order_acquire);
}
// Downward LSFG transitions do not need admission, but prevent another
// quality recovery from starting while their pending graph is prepared.
static inline void dm_quality_recovery_hold(dm_quality_recovery *p,uint64_t now,unsigned hold_ms) {
    uint64_t duration=(uint64_t)hold_ms*UINT64_C(1000000);
    uint64_t end=now>UINT64_MAX-duration?UINT64_MAX:now+duration;
    uint64_t prev=atomic_load_explicit(&p->until_ns,memory_order_relaxed);
    while(prev<end&&!atomic_compare_exchange_weak_explicit(&p->until_ns,&prev,end,
        memory_order_acq_rel,memory_order_relaxed)){}
}
