#ifndef GFX_VK_SPARSE_REGISTRY_H
#define GFX_VK_SPARSE_REGISTRY_H
#include "nvn_hmap.h"

// One allocation per touched 64-slot page; never allocate intermediate
// descriptor IDs just because another pool occupies a high base. All
// lookups and insertions are serialized by the registry owner's mutex.
#define VK_SPARSE_PAGE_SHIFT 6u
#define VK_SPARSE_PAGE_SIZE (1u << VK_SPARSE_PAGE_SHIFT)
typedef struct { nvn_hmap pages; size_t stride; } vk_sparse_registry;

static inline void *vk_sparse_slot(vk_sparse_registry *r, int id, int create) {
    if (id < 0 || !r->stride || r->stride > SIZE_MAX / VK_SPARSE_PAGE_SIZE) return NULL;
    uint32_t key = (uint32_t)id >> VK_SPARSE_PAGE_SHIFT;
    uint8_t *page = nvn_hm_get(&r->pages,&key);
    if (!page && create) {
        page = calloc(VK_SPARSE_PAGE_SIZE,r->stride);
        if (!page) return NULL;
        if (!r->pages.klen) nvn_hm_init(&r->pages,sizeof key);
        nvn_hm_put(&r->pages,&key,page);
    }
    return page ? page + ((uint32_t)id & (VK_SPARSE_PAGE_SIZE-1))*r->stride : NULL;
}
#endif
