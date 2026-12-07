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
