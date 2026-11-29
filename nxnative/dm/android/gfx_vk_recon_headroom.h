#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

// Present-owner, bounded source ledger. The key excludes the selected spatial
// fallback, but includes requested geometry/settings and FG configuration.
// The replay interval includes guest-integrated reconstruction; do not apply
// this prospective *separate presentation reconstruction* budget to that path.
enum { DM_RECON_COST_SLOTS=16, DM_RECON_COST_AGE=8 };
typedef struct { uint64_t words[13]; } dm_recon_cost_key;
typedef struct {
    dm_recon_cost_key key;
    uint64_t ticket,serial;
    unsigned scale,w,h,generated;
    double fg_ms,display_ms;
    int known,display_known,prospective_full;
} dm_recon_cost_row;
typedef struct { dm_recon_cost_row rows[DM_RECON_COST_SLOTS]; } dm_recon_headroom;
typedef struct { uint64_t ticket; float ms; int stressed; } dm_recon_limit;
static inline void dm_recon_headroom_clear(dm_recon_headroom *h) { memset(h,0,sizeof *h); }
static inline void dm_recon_headroom_begin(dm_recon_headroom *h,uint64_t t,const dm_recon_cost_key *key,
        int submitted,uint64_t serial,unsigned scale,unsigned w,unsigned height,unsigned generated,
        int fg_requested,unsigned planned,unsigned accepted) {
    if(!t||accepted>generated||(submitted?(!serial||!scale||!w||!height):(serial||generated)))return;
    // Actual execution is useful even if it cannot represent a future full batch.
    int full=fg_requested?(submitted&&generated&&generated==planned&&generated==accepted):
        (!submitted&&!planned&&!accepted);
    h->rows[t%DM_RECON_COST_SLOTS]=(dm_recon_cost_row){.key=*key,.ticket=t,.serial=serial,
        .scale=scale,.w=w,.h=height,.generated=generated,.known=!submitted,.prospective_full=full};
}
static inline int dm_recon_headroom_complete(dm_recon_headroom *h,uint64_t serial,unsigned scale,
        unsigned w,unsigned height,unsigned generated,double ms) {
    if(!serial||!isfinite(ms)||ms<0.)return 0;
    for(unsigned i=0;i<DM_RECON_COST_SLOTS;i++) {
        dm_recon_cost_row *r=&h->rows[i];
        if(r->ticket&&r->serial==serial&&!r->known&&r->scale==scale&&r->w==w&&r->h==height&&r->generated==generated) {
            r->fg_ms=ms;r->known=1;return 1;
        }
    }
    return 0;
}
static inline int dm_recon_headroom_display(dm_recon_headroom *h,uint64_t t,double ms) {
    if(!t||!isfinite(ms)||ms<0.)return 0;
    dm_recon_cost_row *r=&h->rows[t%DM_RECON_COST_SLOTS];
    if(r->ticket!=t||r->display_known)return 0;
    r->display_ms=ms;r->display_known=1;return 1;
}
static inline dm_recon_limit dm_recon_headroom_limit(const dm_recon_headroom *h,uint64_t t,
        const dm_recon_cost_key *key,double period_ms,float nominal,double (*replay_ms)(uint64_t)) {
    dm_recon_limit p={.ms=nominal};
    if(!(period_ms>0.)||!isfinite(period_ms))return p;
    double worst=0.;
    int full=0;
    for(unsigned age=1;age<=DM_RECON_COST_AGE&&age<t;age++) {
        uint64_t sample=t-age;
        const dm_recon_cost_row *r=&h->rows[sample%DM_RECON_COST_SLOTS];
        if(r->ticket!=sample||!r->known||memcmp(&r->key,key,sizeof *key))continue;
        double replay=replay_ms(sample);
        if(!isfinite(replay)||replay<0.)continue;
        // A missing display measurement is not zero or a fixed 1 ms cost.
        // Its measured subset is only a lower bound on mandatory work.
        double used=replay+r->fg_ms;
        if(r->display_known)used+=r->display_ms;
        if(!isfinite(used))continue;
        if(r->display_known&&r->prospective_full)full=1;
        // Preserve recent full-batch cost across suppression/seed gaps and
        // never ignore an expensive measured subset of the same workload.
        if(!p.ticket||used>worst){worst=used;p.ticket=sample;}
    }
    if(p.ticket){
        double left=period_ms-worst;
        p.stressed=left<=0.;
        // Incomplete observations can reduce but not expand the provisional
        // allowance. Keep the existing measured safety cap pending calibration.
        double ceiling=full?period_ms*.4:nominal;
        p.ms=(float)fmax(.001,fmin(ceiling,left));
    }
    return p;
}
