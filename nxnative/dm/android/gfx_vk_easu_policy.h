#ifndef DM_VK_EASU_POLICY_H
#define DM_VK_EASU_POLICY_H
#include <stdint.h>
enum { DM_EASU_NONE, DM_EASU_FUSED, DM_EASU_STAGED };
typedef struct {
    uint64_t key, generation, retry_after, last_sample, verified;
    unsigned baseline, pairs, wins;
    int valid, preferred;
} dm_easu_policy;
static inline uint64_t dm_easu_after(uint64_t t) {
    return t > UINT64_MAX-120 ? UINT64_MAX : t+120;
}
static inline void dm_easu_policy_workload(dm_easu_policy *p,uint64_t key) {
    if (p->valid && p->key==key) return;
    *p=(dm_easu_policy){.key=key,.generation=p->generation+1,.valid=1};
}
static inline void dm_easu_policy_block(dm_easu_policy *p,uint64_t t) {
    p->preferred=0; p->baseline=p->pairs=p->wins=0;
    p->retry_after=dm_easu_after(t); p->generation++; p->last_sample=p->verified=0;
}
// Bound the evidence lifetime even when eligible draws or query retirement stop.
static inline int dm_easu_policy_expired(const dm_easu_policy *p,uint64_t t) {
    return ((p->baseline || p->pairs) && t>p->last_sample && t-p->last_sample>60) ||
           (p->preferred && t>p->verified && t-p->verified>240);
}
static inline void dm_easu_policy_advance(dm_easu_policy *p,uint64_t t) {
    if (p->valid && dm_easu_policy_expired(p,t)) dm_easu_policy_block(p,t);
}
static inline int dm_easu_policy_probe(const dm_easu_policy *p,uint64_t t) {
    if (!p->valid || !t || t<p->retry_after || t<=p->last_sample || dm_easu_policy_expired(p,t)) return DM_EASU_NONE;
    return p->baseline?DM_EASU_STAGED:DM_EASU_FUSED;
}
static inline void dm_easu_policy_observe(dm_easu_policy *p,uint64_t generation,uint64_t t,int mode,unsigned us) {
    if (generation!=p->generation) return;
    dm_easu_policy_advance(p,t);
    if (generation!=p->generation || mode!=dm_easu_policy_probe(p,t) || mode==DM_EASU_NONE) return;
    if (!us || us>100000) { dm_easu_policy_block(p,t); return; }
    p->last_sample=t;
    if (mode==DM_EASU_FUSED) { p->baseline=us; return; }
    // The staged path must both beat the paired fused pass and stay under
    // a conservative 2.5ms allowance. Four pairs reduce one-off noise.
    if (us>2500 || (p->preferred && us>=p->baseline)) { dm_easu_policy_block(p,t); return; }
    if (p->baseline>=us+150 && (uint64_t)us*100<=(uint64_t)p->baseline*85) ++p->wins;
    p->baseline=0;
    if (++p->pairs==4) {
        p->preferred=p->wins>=3; p->pairs=p->wins=0;
        p->verified=p->preferred?t:0;
        p->retry_after=dm_easu_after(t);
    }
}
#endif
