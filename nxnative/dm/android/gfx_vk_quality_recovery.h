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
enum { DM_RECOVERY_FG, DM_RECOVERY_TEMPORAL };
typedef struct {
    pthread_mutex_t mu;
    uint64_t until_ns, pending_until[2];
    unsigned fg_busy, temporal_busy, staged_busy, first_waiter;
} dm_quality_recovery;
#define DM_QUALITY_RECOVERY_INIT { .mu = PTHREAD_MUTEX_INITIALIZER }
// Cancel only an unadmitted request. Live graph/reservation ownership and
// independent safety holds are retired by their existing completion paths.
static inline void dm_quality_recovery_cancel(dm_quality_recovery *p,unsigned owner) {
    pthread_mutex_lock(&p->mu);
    p->pending_until[owner]=0;
    pthread_mutex_unlock(&p->mu);
}
static inline void dm_quality_recovery_fg_busy(dm_quality_recovery *p,int busy) {
    pthread_mutex_lock(&p->mu);
    p->fg_busy=!!busy;
    pthread_mutex_unlock(&p->mu);
}
static inline uint64_t dm_quality_recovery_end(uint64_t now,unsigned hold_ms) {
    uint64_t duration=(uint64_t)hold_ms*UINT64_C(1000000);
    return now>UINT64_MAX-duration?UINT64_MAX:now+duration;
}
// Each denied, still-eligible caller renews a bounded request. Oldest live
// waiter gets first refusal; a vanished caller cannot reserve the next turn
// indefinitely. Called only inside the short admission transaction.
static inline int dm_quality_recovery_begin_locked(dm_quality_recovery *p,
        uint64_t now, unsigned owner) {
    unsigned other=owner^1u;
    if (owner==DM_RECOVERY_FG?p->fg_busy:p->temporal_busy) return 0;
    int own_live=p->pending_until[owner]>now;
    int other_live=p->pending_until[other]>now;
    if (!own_live) p->first_waiter=other_live?other:owner;
    p->pending_until[owner]=dm_quality_recovery_end(now,500);
    if (p->fg_busy || p->temporal_busy || p->staged_busy || p->until_ns>now ||
        (other_live && p->first_waiter==other)) return 0;
    p->pending_until[owner]=0;
    p->first_waiter=other;
    if (owner==DM_RECOVERY_FG) p->fg_busy=1;
    else p->temporal_busy=1;
    return 1;
}
// Tentative LSFG preflight does not consume a timed lease. Release on
// failure or keep busy until admitted graph work has retired.
static inline int dm_quality_recovery_fg_begin(dm_quality_recovery *p, uint64_t now) {
    if(now==UINT64_MAX||pthread_mutex_trylock(&p->mu))return 0;
    int allowed=dm_quality_recovery_begin_locked(p,now,DM_RECOVERY_FG);
    pthread_mutex_unlock(&p->mu);
    return allowed;
}
static inline int dm_quality_recovery_claim(dm_quality_recovery *p,uint64_t now,unsigned hold_ms) {
    if(!hold_ms||pthread_mutex_trylock(&p->mu))return 0;
    uint64_t end=dm_quality_recovery_end(now,hold_ms);
    int allowed=!p->fg_busy && !p->temporal_busy && !p->staged_busy && p->until_ns<=now && end>now;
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
    int allowed=dm_quality_recovery_begin_locked(p,now,DM_RECOVERY_TEMPORAL);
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

// Staged FSR is experimental and does not renew a waiter. Existing live
// recovery requests get first refusal. No timed hold is consumed here.
static inline int dm_quality_recovery_staged_begin(dm_quality_recovery *p,uint64_t now) {
    if(now==UINT64_MAX||pthread_mutex_trylock(&p->mu))return 0;
    int allowed=!p->fg_busy && !p->temporal_busy && !p->staged_busy &&
        p->until_ns<=now && p->pending_until[DM_RECOVERY_FG]<=now &&
        p->pending_until[DM_RECOVERY_TEMPORAL]<=now;
    if(allowed)p->staged_busy=1;
    pthread_mutex_unlock(&p->mu);
    return allowed;
}
static inline void dm_quality_recovery_staged_finish(dm_quality_recovery *p) {
    pthread_mutex_lock(&p->mu);
    p->staged_busy=0;
    pthread_mutex_unlock(&p->mu);
}
