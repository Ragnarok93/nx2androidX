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

static inline int vk_bc_can_retire(const vkimg_t *im,uint64_t now,uint64_t idle,uint64_t done) {
    // Only dedicated allocations can be returned directly to the driver.
    // The two large arrays in a captured scene remained bound across all
    // submissions. Never infer inactive layers from a whole-array binding.
    return im && im->native_bc_bytes && im->native_bc_bytes<=(64ull<<20) &&
        im->img && im->mem && !im->sub && im->pool && im->off>=0 && im->size>0 &&
        im->off<=INT64_MAX-im->size && (uint64_t)im->size==im->pkg_len &&
        im->target==NVN_TEXTURE_TARGET_2D_ARRAY && im->layers>1 &&
        im->layout==VK_IMAGE_LAYOUT_GENERAL && im->last_use && im->last_use<=done &&
        now>=im->used && now-im->used>=idle && now>=im->pkg_used && now-im->pkg_used>=idle &&
        im->pkg_complete_serial && !im->lin_mem && !im->bc_reload &&
        !im->bc4_mask_disabled && !im->bc_tried && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) &&
        vk_bc_cpu_candidate(im);
}

static inline int vk_bc_remember(vk_bc_cold *c,const akey *key,const vkimg_t *im,uint64_t now) {
    if (c->count>=VK_BC_RETIRED_MAX || now<c->hold_until ||
        key->pool!=im->pool || key->off!=im->off) return 0;
    vk_bc_retired *r=&c->items[c->count++];
    memcpy(&r->key,key,sizeof *key);
    r->address=(uintptr_t)im->pkg_mem;
    r->size=im->pkg_len;
    r->frame=now;
    return 1;
}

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
