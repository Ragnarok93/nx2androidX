#pragma once
#include "gfx_vk_flow_feedback.h"

// Replay-owned, bounded deferred stage samples. The query slot can be reused
// immediately; only the scalar measurement waits for downstream evidence.
enum { DM_GUEST_COST_SLOTS=16 };
typedef struct {uint64_t ticket,generation;float nominal;double ms;} dm_guest_flow_cost_row;
typedef struct {dm_guest_flow_cost_row rows[DM_GUEST_COST_SLOTS];} dm_guest_flow_costs;
static inline void dm_guest_flow_cost_record(dm_guest_flow_costs *q,uint64_t ticket,
        uint64_t generation,float nominal,double ms) {
    if(!ticket||!isfinite(ms)||ms<0.||!(nominal>0.)||!isfinite(nominal))return;
    dm_guest_flow_cost_row *r=&q->rows[ticket%DM_GUEST_COST_SLOTS];
    if(r->ticket>=ticket)return;
    *r=(dm_guest_flow_cost_row){ticket,generation,nominal,ms};
}
static inline unsigned dm_guest_flow_cost_observe(dm_guest_flow_costs *q,dm_flow_budget *p,
        const dm_flow_feedback_view *v,uint64_t now,uint64_t epoch,double (*replay_ms)(uint64_t)) {
    unsigned observed=0;
    // Process in source order: a later ready sample cannot hide an earlier one.
    for(unsigned age=DM_GUEST_COST_SLOTS;age;--age){
        if(age>=now)continue;
        uint64_t t=now-age;
        dm_guest_flow_cost_row *r=&q->rows[t%DM_GUEST_COST_SLOTS];
        if(r->ticket!=t)continue;
        if(r->generation!=p->generation||t<=p->last_sample||p->retry_after){r->ticket=0;continue;}
        float allowance=r->nominal;
        int known=0;
        for(unsigned i=0;i<v->count;i++){
            const dm_flow_feedback_row *f=&v->rows[i];
            if(f->ticket!=t||!f->external_known||!dm_flow_feedback_fresh(f,now,epoch)||
               !f->cadence_us||((f->cadence_us+500u)/1000u)*1000u!=p->key.cadence_us)continue;
            double total=replay_ms(t);
            if(!isfinite(total)||total<r->ms)break;
            // The measured pass is inside replay. Remove it exactly once to
            // compute its replacement allowance, then charge external work.
            double period=f->cadence_us/1000.0;
            // Missing display timing is not a measured 1 ms interval.
            // Keep the sample until the bounded matching horizon expires.
            // On expiry, the measured subset may reduce the nominal budget,
            // but only a complete join may justify expanding it.
            if(!f->display_known&&age<DM_FLOW_FEEDBACK_AGE)break;
            double left=period-(total-r->ms)-f->external_ms;
            if(f->display_known)left-=f->display_ms;
            double limit=f->display_known?period*.4:r->nominal;
            allowance=(float)(left<=.001?.001:left<limit?left:limit);
            known=1;break;
        }
        if(!known&&age<DM_FLOW_FEEDBACK_AGE)break;
        dm_flow_budget_observe(p,r->generation,t,now,allowance,r->ms);
        r->ticket=0;++observed;
    }
    return observed;
}
