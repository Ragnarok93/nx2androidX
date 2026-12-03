#pragma once
#include <stdint.h>
#include <string.h>
enum { VK_PKEY_MEMO_SIZE = 128, VK_PKEY_MEMO_WAYS = 2,
       VK_PKEY_MEMO_SETS = VK_PKEY_MEMO_SIZE / VK_PKEY_MEMO_WAYS };
typedef struct { pkey key; VkPipeline pipeline; } vk_pkey_memo_entry;
// Replay owns this memo exclusively. Two ways preserve frequently alternating
// variants of the same shader/attachment family, with the same entry budget.
typedef struct { vk_pkey_memo_entry entry[VK_PKEY_MEMO_SIZE];
    uint8_t victim[VK_PKEY_MEMO_SETS]; } vk_pkey_memo;
static inline unsigned vk_pkey_memo_index(const pkey *k) {
    uint64_t h = k->key[0] ^ (k->key[1] * UINT64_C(0x9e3779b97f4a7c15)) ^
        (k->key[2] * UINT64_C(0xbf58476d1ce4e5b9)) ^
        ((uint64_t)k->cfmt[0] << 32) ^ ((uint64_t)k->dfmt << 16) ^
        ((uint64_t)k->blend_en << 8) ^ k->topo ^ ((uint64_t)k->guest_filter << 40);
    h ^= h >> 33; h *= UINT64_C(0xff51afd7ed558ccd); h ^= h >> 33;
    return (unsigned)h & (VK_PKEY_MEMO_SETS - 1);
}
static inline VkPipeline vk_pkey_memo_get(vk_pkey_memo *m, const pkey *k) {
    unsigned set=vk_pkey_memo_index(k);
    vk_pkey_memo_entry *e=&m->entry[set*VK_PKEY_MEMO_WAYS];
    for(unsigned way=0;way<VK_PKEY_MEMO_WAYS;way++) {
        if(e[way].pipeline && !memcmp(&e[way].key,k,sizeof *k)) {
            m->victim[set]=(uint8_t)(way^1u);
            return e[way].pipeline;
        }
    }
    return (VkPipeline)0;
}
static inline void vk_pkey_memo_put(vk_pkey_memo *m, const pkey *k, VkPipeline p) {
    if(!p)return;
    unsigned set=vk_pkey_memo_index(k),way=m->victim[set];
    vk_pkey_memo_entry *e=&m->entry[set*VK_PKEY_MEMO_WAYS];
    // Prefer an existing equal key or an unused slot before evicting LRU.
    for(unsigned i=0;i<VK_PKEY_MEMO_WAYS;i++)
        if(e[i].pipeline&&!memcmp(&e[i].key,k,sizeof *k)) {way=i;goto selected;}
    for(unsigned i=0;i<VK_PKEY_MEMO_WAYS;i++)
        if(!e[i].pipeline) {way=i;break;}
selected:
    memcpy(&e[way].key,k,sizeof *k);e[way].pipeline=p;
    m->victim[set]=(uint8_t)(way^1u);
}
