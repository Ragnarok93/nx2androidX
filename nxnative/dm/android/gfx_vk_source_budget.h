#pragma once
#include <stdint.h>
#include <math.h>
#include <string.h>

// Present-owner ledger. Replay-integrated passes are already in replay_ms;
// charge only a separately submitted presentation reconstruction here.
enum { DM_SOURCE_BUDGET_SLOTS=64 };
typedef struct {
    uint64_t ticket,workload;
    double period_ms,recon_ms,display_ms;
    unsigned mode,w,h;
    int separate_recon,recon_known,display_known;
    uint64_t fg_serial,guest_epoch;
    unsigned fg_scale,fg_w,fg_h,fg_generated;
    double fg_ms;
    int guest_valid,fg_tracked,fg_known,gpu_published;
} dm_source_budget_row;
typedef struct {dm_source_budget_row rows[DM_SOURCE_BUDGET_SLOTS];} dm_source_budget;
static inline void dm_source_budget_clear(dm_source_budget *b) {memset(b,0,sizeof *b);}
static inline void dm_source_budget_begin(dm_source_budget *b,uint64_t t,uint64_t workload,
        double period_ms,int separate_recon,unsigned mode,unsigned w,unsigned h) {
    if(!t)return;
    b->rows[t%DM_SOURCE_BUDGET_SLOTS]=(dm_source_budget_row){
        .ticket=t,.workload=workload,.period_ms=period_ms,.mode=mode,.w=w,.h=h,
        .separate_recon=separate_recon,.recon_known=!separate_recon};
}
static inline int dm_source_budget_recon(dm_source_budget *b,uint64_t t,unsigned mode,
        unsigned w,unsigned h,double ms) {
    if(!t||!isfinite(ms)||ms<0)return 0;
    dm_source_budget_row *r=&b->rows[t%DM_SOURCE_BUDGET_SLOTS];
    if(r->ticket!=t||!r->separate_recon||r->recon_known||r->mode!=mode||r->w!=w||r->h!=h)return 0;
    r->recon_ms=ms;r->recon_known=1;return 1;
}
static inline double dm_source_budget_residual(const dm_source_budget *b,uint64_t t,
        uint64_t workload,double replay_ms) {
    if(!t||!(replay_ms>=0)||!isfinite(replay_ms))return NAN;
    const dm_source_budget_row *r=&b->rows[t%DM_SOURCE_BUDGET_SLOTS];
    if(r->ticket!=t||r->workload!=workload||!r->recon_known||!(r->period_ms>0)||!isfinite(r->period_ms))return NAN;
    return r->period_ms-replay_ms-r->recon_ms-(r->display_known?r->display_ms:1.0);
}

// A partial measurement is an upper bound on remaining capacity (display
// cost is nonnegative). It can demonstrate overload but cannot authorize
// additional work. Do not invent a display duration for the live governor.
static inline double dm_source_budget_observed(const dm_source_budget *b,uint64_t t,
        uint64_t workload,double replay_ms,int *complete) {
    *complete=0;
    if(!t||!isfinite(replay_ms)||replay_ms<0.)return NAN;
    const dm_source_budget_row *r=&b->rows[t%DM_SOURCE_BUDGET_SLOTS];
    if(r->ticket!=t||r->workload!=workload||!r->recon_known||
       !(r->period_ms>0.)||!isfinite(r->period_ms))return NAN;
    double left=r->period_ms-replay_ms-r->recon_ms;
    if(r->display_known)left-=r->display_ms;
    if(!isfinite(left))return NAN;
    *complete=r->display_known;
    return left;
}

// Track actual execution independently of acceptance. Seed-only submissions
// have a serial and zero generated outputs. A submitted batch with no query
// remains unknown. Only integrated temporal sources feed guest recovery.
static inline int dm_source_budget_track_fg(dm_source_budget *b,uint64_t t,uint64_t epoch,
        int integrated,int submitted,uint64_t serial,unsigned scale,unsigned w,unsigned h,unsigned generated) {
    if(!t||(epoch&1u)||(submitted?(!serial||!scale||!w||!h):(serial||generated)))return 0;
    dm_source_budget_row *r=&b->rows[t%DM_SOURCE_BUDGET_SLOTS];
    if(r->ticket!=t||r->fg_tracked)return 0;
    r->guest_valid=!!integrated;r->fg_tracked=1;r->guest_epoch=epoch;r->fg_known=!submitted;
    r->fg_serial=serial;r->fg_scale=scale;r->fg_w=w;r->fg_h=h;r->fg_generated=generated;
    return 1;
}
static inline int dm_source_budget_guest_fg(dm_source_budget *b,uint64_t t,uint64_t epoch,
        int enabled,uint64_t serial,unsigned scale,unsigned w,unsigned h,unsigned generated) {
    return dm_source_budget_track_fg(b,t,epoch,1,enabled,serial,scale,w,h,generated);
}
static inline uint64_t dm_source_budget_fg_complete(dm_source_budget *b,uint64_t serial,
        unsigned scale,unsigned w,unsigned h,unsigned generated,double ms) {
    if(!serial||!isfinite(ms)||ms<0.)return 0;
    for(unsigned i=0;i<DM_SOURCE_BUDGET_SLOTS;i++){
        dm_source_budget_row *r=&b->rows[i];
        if(r->fg_tracked&&!r->fg_known&&r->fg_serial==serial&&r->fg_scale==scale&&
           r->fg_w==w&&r->fg_h==h&&r->fg_generated==generated){
            r->fg_ms=ms;r->fg_known=1;return r->ticket;
        }
    }
    return 0;
}
static inline double dm_source_budget_guest_external(const dm_source_budget *b,uint64_t t,uint64_t *epoch) {
    if(!t)return NAN;
    const dm_source_budget_row *r=&b->rows[t%DM_SOURCE_BUDGET_SLOTS];
    if(r->ticket!=t||!r->guest_valid||!r->fg_known||!r->recon_known)return NAN;
    *epoch=r->guest_epoch;return r->fg_ms+r->recon_ms;
}

static inline int dm_source_budget_display(dm_source_budget *b,uint64_t t,double ms) {
    if(!t||!isfinite(ms)||ms<0.)return 0;
    dm_source_budget_row *r=&b->rows[t%DM_SOURCE_BUDGET_SLOTS];
    if(r->ticket!=t||r->display_known)return 0;
    r->display_ms=ms;r->display_known=1;return 1;
}

// All four measured intervals, no nominal display cost or partial FG.
// This is a conservative sum of GPU spans, not exclusive utilization.
static inline double dm_source_budget_full_gpu(const dm_source_budget *b,uint64_t t,
        double replay_ms,uint64_t *epoch) {
    if(!t||!isfinite(replay_ms)||replay_ms<0.)return NAN;
    const dm_source_budget_row *r=&b->rows[t%DM_SOURCE_BUDGET_SLOTS];
    if(r->ticket!=t||!r->fg_tracked||!r->fg_known||!r->recon_known||!r->display_known)return NAN;
    double ms=replay_ms+r->recon_ms+r->fg_ms+r->display_ms;
    if(!isfinite(ms))return NAN;
    *epoch=r->guest_epoch;return ms;
}
