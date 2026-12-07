#pragma once
#include <stdint.h>

enum { VK_UBD_CHANGE_SLOTS = 8 };
typedef struct { uint64_t gen, lo, hi; } vk_ubd_change;
typedef struct { vk_ubd_change row[VK_UBD_CHANGE_SLOTS]; } vk_ubd_changes;

// Replay-owned. A missing revision (landing, drop, or wrapped history)
// is deliberately NOT evidence of a disjoint update.
static inline void vk_ubd_change_record(vk_ubd_changes *h,uint64_t gen,uint64_t lo,uint64_t n) {
    if (!gen || !n || n>UINT64_MAX-lo) return;
    h->row[gen%VK_UBD_CHANGE_SLOTS]=(vk_ubd_change){gen,lo,lo+n};
}
static inline int vk_ubd_changes_disjoint(const vk_ubd_changes *h,uint64_t prior,uint64_t now,uint64_t a,uint64_t n) {
    if(!prior || now<prior || now-prior>VK_UBD_CHANGE_SLOTS || !n || n>UINT64_MAX-a) return 0;
    for(uint64_t i=0;i<now-prior;i++){
        uint64_t gen=now-i;
        const vk_ubd_change *r=&h->row[gen%VK_UBD_CHANGE_SLOTS];
        if(r->gen!=gen || (r->lo<a+n && a<r->hi))return 0;
    }
    return 1;
}
