#pragma once
#include <stdint.h>
#include <string.h>
enum { VK_PKEY_MEMO_SIZE = 128 };
typedef struct { pkey key; VkPipeline pipeline; } vk_pkey_memo_entry;
typedef struct { vk_pkey_memo_entry entry[VK_PKEY_MEMO_SIZE]; } vk_pkey_memo;
static inline unsigned vk_pkey_memo_index(const pkey *k) {
    uint64_t h = k->key[0] ^ (k->key[1] * UINT64_C(0x9e3779b97f4a7c15)) ^
        (k->key[2] * UINT64_C(0xbf58476d1ce4e5b9)) ^
        ((uint64_t)k->cfmt[0] << 32) ^ ((uint64_t)k->dfmt << 16) ^
        ((uint64_t)k->blend_en << 8) ^ k->topo ^ ((uint64_t)k->guest_filter << 40);
    h ^= h >> 33; h *= UINT64_C(0xff51afd7ed558ccd); h ^= h >> 33;
    return (unsigned)h & (VK_PKEY_MEMO_SIZE - 1);
}
static inline VkPipeline vk_pkey_memo_get(const vk_pkey_memo *m, const pkey *k) {
    const vk_pkey_memo_entry *e = &m->entry[vk_pkey_memo_index(k)];
    return e->pipeline && !memcmp(&e->key, k, sizeof *k) ? e->pipeline : (VkPipeline)0;
}
static inline void vk_pkey_memo_put(vk_pkey_memo *m, const pkey *k, VkPipeline p) {
    vk_pkey_memo_entry *e = &m->entry[vk_pkey_memo_index(k)];
    memcpy(&e->key, k, sizeof *k); e->pipeline = p;
}
