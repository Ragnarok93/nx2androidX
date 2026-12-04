#pragma once
#include <stddef.h>
#include "gfx_vk_fg_timing.h"
#include "gfx_vk_fg_flow.h"

// Pure policy. The backend owns resources and must acknowledge every request.
// All elapsed intervals are seconds of eligible real-frame cadence, not pauses.
enum { FG_FLOW_HOLD, FG_FLOW_DOWN, FG_FLOW_UP, FG_FLOW_ROLLBACK };
typedef struct { unsigned pct,reason; } dm_fg_flow_request;
typedef struct {
    uint64_t epoch,last;
    unsigned applied,pending,prior,pending_reason,probe_count,min,max,step,failed_requests;
    double down,up,backoff,baseline,base_budget,probe_time,probe_sum;
    int probe;
} dm_fg_governor;
static inline void dm_fg_governor_reset(dm_fg_governor *g,unsigned initial,uint64_t epoch) {
    *g=(dm_fg_governor){.epoch=epoch,.applied=initial<25?25:initial>100?100:initial,.min=25,.max=100,.step=10};
}
static inline void dm_fg_governor_preset(dm_fg_governor *g,int requested) {
    dm_fg_flow_range r=dm_fg_flow_bounds(requested);
    g->min=r.min;g->max=r.max;g->step=requested<0?5:10;
}
static inline void dm_fg_governor_gap(dm_fg_governor *g) {
    g->down=g->up=0;
    g->probe_time=g->probe_sum=0;
}
static inline dm_fg_flow_request dm_fg_governor_request(dm_fg_governor *g,unsigned pct,unsigned why) {
    g->pending=pct;g->pending_reason=why;
    g->down=g->up=0;
    return (dm_fg_flow_request){pct,why};
}
static inline void dm_fg_governor_ack(dm_fg_governor *g,int success,uint64_t epoch) {
    if (!g->pending) return;
    if (success) {
        g->prior=g->applied;g->applied=g->pending;
        g->probe=g->pending_reason==FG_FLOW_DOWN;
        g->epoch=epoch;g->last=0;
        g->failed_requests=0;
        g->backoff=2.0;
    } else {
        g->probe=0;
        // Failed graph admission/builds can repeat at unchanged memory or
        // thermal pressure. Back off without weakening either safety limit.
        g->backoff=(double)(2u<<g->failed_requests);
        if(g->failed_requests<4)++g->failed_requests;
    }
    g->pending=g->pending_reason=0;
    dm_fg_governor_gap(g);
}
// A competing owner refused admission before any graph work began. Keep
// the earned dwell, but require another quarter second of uninterrupted
// eligible real-source observations before requesting again. Any gap or
// loss of eligibility discards the credit through the normal observe path.
static inline void dm_fg_governor_defer(dm_fg_governor *g) {
    if (!g->pending || g->pending_reason!=FG_FLOW_UP) return;
    g->pending=g->pending_reason=0;
    dm_fg_governor_gap(g);
    g->up=3.75;
}
static inline double dm_fg_predicted_ms(const dm_fg_timing *s,unsigned pct) {
    double ratio=(double)pct/s->scale;
    return s->copy_ms+s->output_ms+(s->mip_ms+s->shared_ms+s->refine_ms)*ratio*ratio;
}
static inline dm_fg_flow_request dm_fg_governor_observe(dm_fg_governor *g,const dm_fg_timing *s,
        double budget,double elapsed,int accepted,int recover) {
    dm_fg_flow_request hold={g->applied,FG_FLOW_HOLD};
    if (s->epoch!=g->epoch || s->serial<=g->last) return hold;
    if (g->last && s->serial!=g->last+1) dm_fg_governor_gap(g);
    g->last=s->serial;
    if (!dm_fg_timing_fresh(s,g->epoch,g->last-1) || s->scale!=g->applied ||
        !accepted || !isfinite(budget) || !(elapsed>0) ||
        !isfinite(elapsed) || !(s->total_ms>0) || !isfinite(s->total_ms)) {
        dm_fg_governor_gap(g);return hold;
    }
    if (elapsed>.25) {dm_fg_governor_gap(g);elapsed=.25;}
    if (g->pending) return hold;
    if (g->backoff>0) {g->backoff-=elapsed;if(g->backoff>1e-9)return hold;g->backoff=0;}
    if (g->probe) {
        // Compare only the same generation workload and approximately the
        // same available budget. Incomparable probes never justify rollback.
        if (!(budget>0) || !(g->base_budget>0) || s->generated!=g->probe_count ||
            fabs(budget-g->base_budget)>.15*g->base_budget) {
            g->probe=0;dm_fg_governor_gap(g);return hold;
        }
        g->probe_time+=elapsed;g->probe_sum+=s->total_ms*elapsed;
        if (g->probe_time+.000001<.5) return hold;
        double gain=g->baseline-g->probe_sum/g->probe_time;
        g->probe=0;
        if (gain<.25 || gain<.05*g->baseline)
            return dm_fg_governor_request(g,g->prior,FG_FLOW_ROLLBACK);
        dm_fg_governor_gap(g);return hold;
    }
    unsigned lower=g->applied>g->min+g->step?g->applied-g->step:g->min;
    unsigned upper=g->applied+g->step<g->max?g->applied+g->step:g->max;
    if (lower<g->applied && s->total_ms>=.90*budget &&
        s->total_ms-dm_fg_predicted_ms(s,lower)>=.25) {
        g->up=0;g->down+=elapsed;
        if (g->down+.000001>=.4) {
            g->baseline=s->total_ms;g->base_budget=budget;g->probe_count=s->generated;
            return dm_fg_governor_request(g,lower,FG_FLOW_DOWN);
        }
    } else if (recover && upper>g->applied && dm_fg_predicted_ms(s,upper)<=.82*budget) {
        g->down=0;g->up+=elapsed;
        if (g->up+.000001>=4.0) return dm_fg_governor_request(g,upper,FG_FLOW_UP);
    } else dm_fg_governor_gap(g);
    return hold;
}

// A partial budget cannot establish profitability of a rollback (which
// increases quality) or authorize upward dwell. Known overload can still
// justify downward relief using the upper bound on residual capacity.
static inline dm_fg_flow_request dm_fg_governor_observe_budget(dm_fg_governor *g,const dm_fg_timing *s,
        double budget,double elapsed,int accepted,int recover,int complete) {
    if(!complete && s->epoch==g->epoch && s->serial>g->last && g->probe) {
        g->probe=0;dm_fg_governor_gap(g);
    }
    return dm_fg_governor_observe(g,s,budget,elapsed,accepted,recover&&complete);
}

// Delivery failure is not a GPU timing failure. A completed generated batch
// may justify measured downward relief even if some outputs were rejected,
// but only when its real source was accepted. It never earns recovery credit
// or proves a rollback profitable. Negative delivery means real rejected.
static inline dm_fg_flow_request dm_fg_governor_observe_delivery(dm_fg_governor *g,const dm_fg_timing *s,
        double budget,double elapsed,int delivered,int recover,int complete) {
    int accepted=delivered>=0 && (unsigned)delivered==s->generated && s->generated && !s->transition;
    int relief=delivered>=0 && (unsigned)delivered<s->generated && !s->transition;
    if (!accepted && s->epoch==g->epoch && s->serial>g->last) g->up=0;
    return dm_fg_governor_observe_budget(g,s,budget,elapsed,accepted||relief,
        recover&&accepted,complete&&accepted);
}

// Join asynchronous GPU observations with their original source, in serial
// order. A missing replay measurement is not evidence of pressure or a gap.
// Do not credit a later serial ahead of an unresolved older observation.
enum { DM_FG_SHADOW_ROWS=8 };
typedef struct {
    uint64_t serial,workload,ticket;
    double elapsed;
    int accepted; // generated outputs accepted, or -1 if the real source was rejected
    dm_fg_timing timing;
} dm_fg_shadow_row;
static inline void dm_fg_shadow_register(dm_fg_shadow_row *rows,uint64_t serial,
        uint64_t workload,uint64_t ticket,double elapsed,int accepted) {
    if (!serial || !ticket) return;
    rows[serial%DM_FG_SHADOW_ROWS]=(dm_fg_shadow_row){.serial=serial,.workload=workload,
        .ticket=ticket,.elapsed=elapsed,.accepted=accepted};
}
static inline int dm_fg_shadow_store(dm_fg_shadow_row *rows,const dm_fg_timing *s,
        uint64_t workload,uint64_t ticket,uint64_t epoch,uint64_t last) {
    if (!s->valid || s->epoch!=epoch || !s->serial || s->serial<=last) return 0;
    dm_fg_shadow_row *r=&rows[s->serial%DM_FG_SHADOW_ROWS];
    if (r->serial!=s->serial || r->workload!=workload || !r->ticket ||
        ticket<r->ticket || ticket-r->ticket>DM_FG_SHADOW_ROWS) return 0;
    r->timing=*s;return 1;
}
static inline dm_fg_shadow_row *dm_fg_shadow_oldest(dm_fg_shadow_row *rows,
        uint64_t workload,uint64_t last) {
    dm_fg_shadow_row *oldest=NULL;
    for (unsigned i=0;i<DM_FG_SHADOW_ROWS;i++) {
        dm_fg_shadow_row *r=&rows[i];
        if (r->serial>last && r->workload==workload && r->ticket &&
            (!oldest || r->serial<oldest->serial)) oldest=r;
    }
    return oldest;
}
