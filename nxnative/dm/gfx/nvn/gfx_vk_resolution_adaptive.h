#ifndef NX_RS_ADAPTIVE_H
#define NX_RS_ADAPTIVE_H
#include "gfx_vk_resolution_range.h"
// Backend target policy, separate from engine CVar dynamic resolution.
// Percent is a request, not measured physical scale.
typedef struct {
    unsigned min,max,scale,budget_us,bad,good;
    uint64_t last,after;
    int valid;
} nx_rs_adaptive;
static inline unsigned nx_rs_budget(unsigned fps) {
    return fps==30?33333:fps==40?25000:fps==60?16667:0;
}
static inline int nx_rs_adaptive_reset(nx_rs_adaptive *s,unsigned min,unsigned max,unsigned fps,uint64_t frame) {
    if (!s || !nx_rs_scale_step(min) || !nx_rs_scale_step(max) || min>max) return 0;
    *s=(nx_rs_adaptive){.min=min,.max=max,.scale=max,.budget_us=nx_rs_budget(fps),.after=frame};
    return 1;
}
// Sample each completed source once. Reject unknown or CPU-limited overload.
// Reserve 5% for timing jitter. Near-budget samples erode overload evidence
// gradually so one slightly faster frame cannot hide sustained GPU overload.
// Decrease after 12 net misses and recover after 60 frames with headroom.
static inline int nx_rs_adaptive_sample(nx_rs_adaptive *s,uint64_t frame,unsigned gpu,unsigned cpu) {
    if (!s || !s->budget_us || frame<=s->after || (s->valid && frame<=s->last)) return 0;
    if (s->valid && frame-s->last>1) s->bad=s->good=0;
    s->last=frame; s->valid=1;
    if (!gpu || !cpu || gpu>500000 || cpu>500000) { s->bad=s->good=0; return 0; }
    unsigned before=s->scale;
    // Near the CPU limit, require a real GPU miss before dropping. For
    // example, 15.5 ms CPU and 25 ms GPU can still benefit at 60 FPS.
    // Quality increases always need headroom on both processors.
    if (cpu>=s->budget_us || (cpu>=s->budget_us*9/10 && gpu<=s->budget_us)) {
        s->bad=s->good=0;
        return 0;
    }
    if (gpu>s->budget_us*95/100) {
        s->good=0;
        if (++s->bad>=12) { if (s->scale>s->min) s->scale-=NX_RS_STEP; s->bad=0; }
    } else if (gpu<s->budget_us*7/10) {
        s->bad=0;
        if (++s->good>=60) { if (s->scale<s->max) s->scale+=NX_RS_STEP; s->good=0; }
    } else {
        s->good=0;
        if (gpu<s->budget_us*85/100) s->bad=0;
        else if (s->bad) --s->bad;
    }
    return before!=s->scale;
}
static inline void nx_rs_adaptive_requested(nx_rs_adaptive *s,uint64_t frame) {
    s->after=frame; s->bad=s->good=0;
}
#endif
