// Private to the replay cache. All entries and transitions are protected
// by g_img_mu. A retired key cannot hold an image, view or guest allocation.
#pragma once
#include <stdint.h>
#include <string.h>

enum { VK_BC_RETIRED_MAX=64, VK_BC_RELOAD_HOLD=5400 };
typedef struct {
    akey key;
    uintptr_t address;
    uint64_t size, frame;
} vk_bc_retired;
typedef struct {
    vk_bc_retired items[VK_BC_RETIRED_MAX];
    unsigned count;
    uint64_t hold_until;
} vk_bc_cold;

// Called only on successful creation, never on cache hits. Invalidate all
// intersecting records even when the new image is a different interpretation.
// Unknown spans invalidate the pool. No old guest pointer is dereferenced.
static inline int vk_bc_claim(vk_bc_cold *c,const akey *key,uintptr_t address,
                              uint64_t size,uint64_t now) {
    int reload=0;
    for (unsigned i=0;i<c->count;) {
        const vk_bc_retired *r=&c->items[i];
        if (r->key.pool!=key->pool) { i++; continue; }
        int valid=key->off>=0 && size && size<=(uint64_t)(INT64_MAX-key->off);
        if (valid && (key->off+(int64_t)size<=r->key.off ||
                      r->key.off+(int64_t)r->size<=key->off)) { i++; continue; }
        if (valid && r->address==address && size==r->size &&
            !memcmp(&r->key,key,sizeof *key)) {
            reload=1;
            // Avoid repeating expensive uploads on a scene transition loop.
            if (now>=r->frame && now-r->frame<VK_BC_RELOAD_HOLD)
                c->hold_until=now+VK_BC_RELOAD_HOLD;
        }
        --c->count;
        if (i!=c->count) memcpy(&c->items[i],&c->items[c->count],sizeof *r);
    }
    return reload;
}

static inline void vk_bc_forget_pool(vk_bc_cold *c,uint64_t pool) {
    akey all={.pool=pool};
    (void)vk_bc_claim(c,&all,0,0,0);
}
