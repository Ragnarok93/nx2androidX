#pragma once
#include <stdint.h>

// Protected by the presentation queue mutex. A source-only proof names
// exactly the native source currently owned by the FIFO worker, never a
// later source, an external image, a redraw, or a completed WSI request.
typedef struct { uint64_t active_native,submitted; } dm_present_source;
static inline void dm_present_source_begin(dm_present_source *s,uint64_t ticket,int native) {
    s->active_native=native?ticket:0;s->submitted=0;
}
static inline int dm_present_source_submit(dm_present_source *s,uint64_t ticket) {
    if(!ticket||s->active_native!=ticket||s->submitted==ticket)return 0;
    s->submitted=ticket;return 1;
}
static inline void dm_present_source_end(dm_present_source *s) { *s=(dm_present_source){0}; }
static inline int dm_present_source_ready(const dm_present_source *s,uint64_t ticket,uint64_t retired,int source_only) {
    return retired>=ticket || (source_only&&ticket&&s->submitted==ticket);
}
