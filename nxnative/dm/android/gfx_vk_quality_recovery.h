#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
// One cross-thread recovery window. This is an admission lease, not a GPU
// fence or a resource owner. Only quality increases consume it; emergency
// fallbacks and explicit user changes never wait for lease expiry.
// Serialize the busy bit and deadline as one transaction. Probe admission
// is nonblocking; mandatory publications take only this short CPU lock,
// which is never held across graph work, external calls or GPU waits.
typedef struct { pthread_mutex_t mu; uint64_t until_ns; unsigned fg_busy, temporal_busy; } dm_quality_recovery;
#define DM_QUALITY_RECOVERY_INIT { .mu = PTHREAD_MUTEX_INITIALIZER }
static inline void dm_quality_recovery_fg_busy(dm_quality_recovery *p,int busy) {
    pthread_mutex_lock(&p->mu);
    p->fg_busy=!!busy;
    pthread_mutex_unlock(&p->mu);
}
// Tentative LSFG preflight does not consume a timed lease. Release on
// failure or keep busy until admitted graph work has retired.
static inline int dm_quality_recovery_fg_begin(dm_quality_recovery *p, uint64_t now) {
    if(pthread_mutex_trylock(&p->mu))return 0;
    int allowed=!p->fg_busy && !p->temporal_busy && p->until_ns<=now;
    if(allowed)p->fg_busy=1;
    pthread_mutex_unlock(&p->mu);
    return allowed;
}
static inline uint64_t dm_quality_recovery_end(uint64_t now,unsigned hold_ms) {
    uint64_t duration=(uint64_t)hold_ms*UINT64_C(1000000);
    return now>UINT64_MAX-duration?UINT64_MAX:now+duration;
}
static inline int dm_quality_recovery_claim(dm_quality_recovery *p,uint64_t now,unsigned hold_ms) {
    if(!hold_ms||pthread_mutex_trylock(&p->mu))return 0;
    uint64_t end=dm_quality_recovery_end(now,hold_ms);
    int allowed=!p->fg_busy && !p->temporal_busy && p->until_ns<=now && end>now;
    if(allowed)p->until_ns=end;
    pthread_mutex_unlock(&p->mu);
    return allowed;
}
// Downward LSFG transitions need no admission; publish their quiet interval
// independently of probe admission and never shorten a live lease.
static inline void dm_quality_recovery_hold(dm_quality_recovery *p,uint64_t now,unsigned hold_ms) {
    uint64_t end=dm_quality_recovery_end(now,hold_ms);
    pthread_mutex_lock(&p->mu);
    if(p->until_ns<end)p->until_ns=end;
    pthread_mutex_unlock(&p->mu);
}
// The single present-thread temporal owner reserves before preparing work.
// Only a successful submission converts that reservation into a timed hold.
static inline int dm_quality_recovery_temporal_begin(dm_quality_recovery *p,uint64_t now) {
    if(now==UINT64_MAX||pthread_mutex_trylock(&p->mu))return 0;
    int allowed=!p->fg_busy && !p->temporal_busy && p->until_ns<=now;
    if(allowed)p->temporal_busy=1;
    pthread_mutex_unlock(&p->mu);
    return allowed;
}
static inline void dm_quality_recovery_temporal_finish(dm_quality_recovery *p,uint64_t now,unsigned hold_ms) {
    pthread_mutex_lock(&p->mu);
    if(p->temporal_busy) {
        if(hold_ms) {
            uint64_t end=dm_quality_recovery_end(now,hold_ms);
            if(p->until_ns<end)p->until_ns=end;
        }
        p->temporal_busy=0;
    }
    pthread_mutex_unlock(&p->mu);
}
