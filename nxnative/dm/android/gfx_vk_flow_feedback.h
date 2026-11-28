#pragma once
#include <pthread.h>
#include <math.h>
#include "gfx_vk_flow_budget.h"

// Single present-owner publisher, replay-owner nonblocking snapshot. Keep
// enough consecutive real observations to survive asynchronous batching.
enum { DM_FLOW_FEEDBACK_SLOTS=16, DM_FLOW_FEEDBACK_AGE=8 };
typedef struct { uint64_t ticket,epoch; uint32_t cadence_us; int stressed; double external_ms,display_ms; int external_known,display_known; } dm_flow_feedback_row;
typedef struct {
    pthread_mutex_t mu;
    uint64_t latest;
    dm_flow_feedback_row rows[DM_FLOW_FEEDBACK_SLOTS];
} dm_flow_feedback;
#define DM_FLOW_FEEDBACK_INIT {.mu=PTHREAD_MUTEX_INITIALIZER}
typedef struct { unsigned count; dm_flow_feedback_row rows[DM_FLOW_FEEDBACK_AGE]; } dm_flow_feedback_view;
static inline void dm_flow_feedback_publish(dm_flow_feedback *f,uint64_t ticket,uint64_t epoch,
        uint32_t cadence_us,int stressed) {
    if(!ticket||(epoch&1u))return;
    pthread_mutex_lock(&f->mu);
    if(ticket>f->latest){
        f->rows[ticket%DM_FLOW_FEEDBACK_SLOTS]=(dm_flow_feedback_row){.ticket=ticket,.epoch=epoch,.cadence_us=cadence_us,.stressed=!!stressed};
        f->latest=ticket;
    }
    pthread_mutex_unlock(&f->mu);
}
// Add completed downstream costs to an existing real-source observation.
// A late result must never recreate a recycled feedback row.
static inline int dm_flow_feedback_external(dm_flow_feedback *f,uint64_t ticket,uint64_t epoch,double ms) {
    if(!ticket||!isfinite(ms)||ms<0.)return 0;
    pthread_mutex_lock(&f->mu);
    dm_flow_feedback_row *r=&f->rows[ticket%DM_FLOW_FEEDBACK_SLOTS];
    int ok=r->ticket==ticket&&r->epoch==epoch&&!r->external_known;
    if(ok){r->external_ms=ms;r->external_known=1;}
    pthread_mutex_unlock(&f->mu);return ok;
}
static inline int dm_flow_feedback_display(dm_flow_feedback *f,uint64_t ticket,uint64_t epoch,double ms) {
    if(!ticket||!isfinite(ms)||ms<0.)return 0;
    pthread_mutex_lock(&f->mu);
    dm_flow_feedback_row *r=&f->rows[ticket%DM_FLOW_FEEDBACK_SLOTS];
    int ok=r->ticket==ticket&&r->epoch==epoch&&!r->display_known;
    if(ok){r->display_ms=ms;r->display_known=1;}
    pthread_mutex_unlock(&f->mu);return ok;
}
static inline int dm_flow_feedback_fresh(const dm_flow_feedback_row *r,uint64_t now,uint64_t epoch) {
    return r->ticket&&r->ticket<now&&now-r->ticket<=DM_FLOW_FEEDBACK_AGE&&
        dm_lifecycle_source_current(r->epoch,epoch);
}
static inline int dm_flow_feedback_read(dm_flow_feedback *f,uint64_t now,uint64_t epoch,dm_flow_feedback_view *v) {
    // Contention leaves the previous view intact; callers recheck its age.
    if(pthread_mutex_trylock(&f->mu))return 0;
    v->count=0;
    for(unsigned age=DM_FLOW_FEEDBACK_AGE;age;--age){
        if(age>=now)continue;
        uint64_t t=now-age;
        dm_flow_feedback_row r=f->rows[t%DM_FLOW_FEEDBACK_SLOTS];
        if(r.ticket==t&&dm_flow_feedback_fresh(&r,now,epoch))v->rows[v->count++]=r;
    }
    pthread_mutex_unlock(&f->mu);return 1;
}
static inline int dm_flow_feedback_cadence(const dm_flow_feedback_view *v,uint64_t now,uint64_t epoch,uint32_t *cadence_us) {
    for(unsigned i=v->count;i;--i){
        const dm_flow_feedback_row *r=&v->rows[i-1];
        if(dm_flow_feedback_fresh(r,now,epoch)){*cadence_us=r->cadence_us;return 1;}
    }
    return 0;
}
static inline uint64_t dm_flow_feedback_apply(dm_flow_budget *p,const dm_flow_feedback_view *v,
        uint64_t now,uint64_t epoch,uint64_t since,int local_stress) {
    if(local_stress){
        dm_flow_budget_pressure(p,now,1);p->recovery_quiet=0;return 0;
    }
    uint64_t latest=0;
    for(unsigned i=0;i<v->count;++i){
        const dm_flow_feedback_row *r=&v->rows[i];
        if(!dm_flow_feedback_fresh(r,now,epoch)||r->ticket<since||r->ticket<p->last_pressure||
            ((r->cadence_us+500u)/1000u)*1000u!=p->key.cadence_us)continue;
        uint64_t before=p->retry_after;
        dm_flow_budget_pressure(p,r->ticket,r->stressed);
        if(!before&&p->retry_after){
            // Delayed evidence can trigger demotion, but its cooldown starts
            // at the current real source, never at an already retired one.
            uint64_t delay=now-r->ticket;
            p->retry_after=p->retry_after>UINT64_MAX-delay?UINT64_MAX:p->retry_after+delay;
            p->last_pressure=now;return 0;
        }
        latest=r->stressed?0:r->ticket;
    }
    if(!latest||latest!=p->last_pressure){
        if(p->retry_after)p->recovery_quiet=0;
        return 0;
    }
    return latest;
}
