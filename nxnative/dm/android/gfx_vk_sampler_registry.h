#ifndef GFX_VK_SAMPLER_REGISTRY_H
#define GFX_VK_SAMPLER_REGISTRY_H
#include "gfx_vk_sparse_registry.h"

// Registry owner holds g_rmu for every operation. VkSampler objects are
// still shared by parameters and remain alive for the existing device lifetime.
// Bind sequences may live in reusable guest command memory indefinitely;
// replay completion alone cannot retire them. Store history only for rewritten
// IDs, in ascending sequence order, until command ownership can be established.
typedef struct { samp_par p; uint64_t seq; } sreg_ver;
typedef struct { sreg_ver cur,*old; size_t nold,cap; VkSampler sampler; int ok; } sreg_entry;
static inline sreg_entry *vk_sreg_find(vk_sparse_registry *r,int id) {
    sreg_entry *e=id>0?vk_sparse_slot(r,id,0):NULL;
    return e && e->ok?e:NULL;
}
// -1 allocation failure (no change), 0 unchanged, 1 changed. The caller
// publishes the next sequence/generation only on a successful change.
static inline int vk_sreg_update(sreg_entry *e,const samp_par *p) {
    if(e->ok && !memcmp(&e->cur.p,p,sizeof(*p))) return 0;
    if(e->ok) {
        if(e->nold==e->cap) {
            if(e->cap>SIZE_MAX/2/sizeof(*e->old)) return -1;
            size_t cap=e->cap?e->cap*2:4;
            sreg_ver *old=realloc(e->old,cap*sizeof(*old));
            if(!old) return -1;
            e->old=old;e->cap=cap;
        }
        e->old[e->nold++]=e->cur;
    }
    e->cur.p=*p;e->ok=1;e->sampler=VK_NULL_HANDLE;
    return 1;
}
static inline const samp_par *vk_sreg_at(const sreg_entry *e,uint64_t seq) {
    if(!e || !e->ok) return NULL;
    if(!seq || e->cur.seq<=seq) return &e->cur.p;
    size_t lo=0,hi=e->nold;
    while(lo<hi) {
        size_t mid=lo+(hi-lo)/2;
        if(e->old[mid].seq<=seq) lo=mid+1;
        else hi=mid;
    }
    return lo?&e->old[lo-1].p:NULL; // absent at bind, never substitute a future version
}
#endif
