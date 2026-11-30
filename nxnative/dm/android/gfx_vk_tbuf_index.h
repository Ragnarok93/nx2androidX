#pragma once
#include "nvn_hmap.h"

typedef struct { uint64_t mem, pool; uint32_t fmt, n; } tbkey;
typedef struct vk_tbuf_node {
    tbkey key;
    struct vk_tbuf_node *next;
} vk_tbuf_node;

// Caller holds the view-cache mutex. Only cache misses allocate a node.
// The primary map remains the hot lookup path; this index owns keys only.
static inline void vk_tbuf_index_put(nvn_hmap *cache, nvn_hmap *index,
        const tbkey *key, void *view) {
    vk_tbuf_node *node=malloc(sizeof *node);
    if (!node) abort(); // same allocation policy as nvn_hm_grow
    node->key=*key;
    node->next=nvn_hm_get(index,&key->pool);
    nvn_hm_put(index,&key->pool,node);
    nvn_hm_put(cache,key,view);
}

// Remove at most capacity views from this pool. No other pool is scanned.
// The caller retires returned Vulkan handles after unlocking.
static inline unsigned vk_tbuf_index_take(nvn_hmap *cache,nvn_hmap *index,
        uint64_t serial,void **views,unsigned capacity) {
    if (!capacity) return 0;
    vk_tbuf_node *node=nvn_hm_del(index,&serial);
    unsigned n=0;
    while (node && n<capacity) {
        vk_tbuf_node *next=node->next;
        void *view=nvn_hm_del(cache,&node->key);
        free(node);
        node=next;
        if (view) views[n++]=view;
    }
    if (node) nvn_hm_put(index,&serial,node);
    return n;
}
