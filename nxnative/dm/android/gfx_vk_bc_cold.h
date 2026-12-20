// Eligibility and recording require the full renderer image definition.
// Key invalidation alone is shared with resolution and format alias handling.
#pragma once
#include "gfx_vk_bc_retired.h"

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
