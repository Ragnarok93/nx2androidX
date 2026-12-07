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

// Before dispatch, count the contiguous ready prefix, keeping one slot
// for the required real output. A later ready slot alone is not proof
// that the preceding optional commands can be recorded without waiting.
static inline unsigned dm_present_preflight_capacity(uint32_t cursor,int (*ready)(unsigned)) {
    if(!ready)return 0;
    unsigned n=0;
    while(n<4 && ready((cursor+n)%8)) ++n;
    return n?n-1:0;
}
