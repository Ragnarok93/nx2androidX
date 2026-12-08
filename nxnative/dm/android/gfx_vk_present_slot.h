#pragma once
#include <stdint.h>

// A single present owner controls these eight command/fence slots. Choose
// a known-ready real slot before recording optional images. Optional use
// is restricted to the preceding distinct slots; failed optional attempts
// never consume the reservation. This does not reserve a WSI image.
struct dm_present_slot_plan {uint32_t real_cursor;unsigned optional_limit;int reserved;};
static inline struct dm_present_slot_plan dm_present_reserve_real(uint32_t cursor,
        unsigned planned,int (*ready)(unsigned)) {
    struct dm_present_slot_plan p={cursor,0,0};
    if(!planned || planned>3 || !ready)return p;
    for(unsigned i=planned+1;i>0;i--) {
        unsigned ahead=i-1;
        uint32_t real=cursor+ahead;
        if(ready(real%8))return (struct dm_present_slot_plan){real,ahead,1};
    }
    return p;
}

// Real-only outputs may reuse a previously proven ready fence without
// another driver poll. Never apply this to a committed generated prefix.
static inline uint32_t dm_present_ready_cursor(uint32_t cursor,unsigned ready_mask) {
    ready_mask &= 255u;
    if (!ready_mask) return cursor;
    for (unsigned i=0;i<8;++i)
        if (ready_mask&(1u<<((cursor+i)%8))) return cursor+i;
    return cursor;
}

// Before generation only, prefer a contiguous group of already-proven
// ready slots. Keep the cursor on ties or when no group holds both a
// generated and a real output. No fence query or ownership change here.
static inline uint32_t dm_present_batch_cursor(uint32_t cursor,unsigned ready_mask) {
    ready_mask &= 255u;
    if (!ready_mask || ready_mask==255u) return cursor;
    unsigned best=0;
    uint32_t selected=cursor;
    for (unsigned i=0;i<8;++i) {
        unsigned n=0;
        while(n<4 && (ready_mask&(1u<<((cursor+i+n)%8)))) ++n;
        if (!i) best=n;
        else if (n>=2 && n>best) {best=n;selected=cursor+i;}
        if (best==4) break;
    }
    return selected;
}

// Before dispatch, count the contiguous ready prefix, keeping one slot
// for the required real output. A later ready slot alone is not proof
// that the preceding optional commands can be recorded without waiting.
static inline unsigned dm_present_preflight_capacity(uint32_t cursor,int (*ready)(unsigned)) {
    if(!ready)return 0;
    unsigned n=0;
    while(n<4 && ready((cursor+n)%8)) ++n;
    return n?n-1:0;
}
