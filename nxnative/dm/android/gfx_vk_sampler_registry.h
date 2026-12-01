#ifndef GFX_VK_SAMPLER_REGISTRY_H
#define GFX_VK_SAMPLER_REGISTRY_H
#include "gfx_vk_sparse_registry.h"

// Registry owner holds g_rmu for every operation. VkSampler objects are
// still shared by parameters and remain alive for the existing device lifetime.
enum { SREG_OLD = 3 };
typedef struct { samp_par p; uint64_t seq; } sreg_ver;
typedef struct { sreg_ver cur,old[SREG_OLD]; VkSampler sampler; int ok; } sreg_entry;
static inline sreg_entry *vk_sreg_find(vk_sparse_registry *r,int id) {
    sreg_entry *e=id>0?vk_sparse_slot(r,id,0):NULL;
    return e && e->ok?e:NULL;
}
// The caller publishes the next sequence/generation only on a change.
static inline int vk_sreg_update(sreg_entry *e,const samp_par *p) {
    if(e->ok && !memcmp(&e->cur.p,p,sizeof(*p))) return 0;
    if(e->ok) {
        memmove(e->old+1,e->old,sizeof(e->old[0])*(SREG_OLD-1));
        e->old[0]=e->cur;
    }
    e->cur.p=*p;e->ok=1;e->sampler=VK_NULL_HANDLE;
    return 1;
}
static inline const samp_par *vk_sreg_at(const sreg_entry *e,uint64_t seq) {
    if(!e || !e->ok) return NULL;
    if(!seq || e->cur.seq<=seq) return &e->cur.p;
    for(int k=0;k<SREG_OLD;k++)
        if(e->old[k].seq && e->old[k].seq<=seq) return &e->old[k].p;
    return &e->cur.p; // Preserve existing too-old fallback.
}
#endif
