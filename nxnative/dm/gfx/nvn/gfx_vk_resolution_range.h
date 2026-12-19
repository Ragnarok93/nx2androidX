#ifndef NX_RS_RANGE_H
#define NX_RS_RANGE_H
#include <stdint.h>

// Shared by the standalone menu, source-frame policy and Vulkan replay.
enum { NX_RS_MIN = 75, NX_RS_MAX = 200, NX_RS_STEP = 5,
       NX_RS_INTERVALS = (NX_RS_MAX - NX_RS_MIN) / NX_RS_STEP };
static inline int nx_rs_scale_step(unsigned p) {
    return p >= NX_RS_MIN && p <= NX_RS_MAX && p % NX_RS_STEP == 0;
}
static inline unsigned nx_rs_snap(int p) {
    if (p <= NX_RS_MIN) return NX_RS_MIN;
    if (p >= NX_RS_MAX) return NX_RS_MAX;
    return ((p + NX_RS_STEP / 2) / NX_RS_STEP) * NX_RS_STEP;
}
static inline int nx_rs_slider_value(float fraction) {
    if (!(fraction > 0)) return NX_RS_MIN;
    if (fraction >= 1) return NX_RS_MAX;
    return NX_RS_MIN + NX_RS_STEP * (int)(fraction * NX_RS_INTERVALS + 0.5f);
}
static inline float nx_rs_slider_fraction(int value) {
    return (float)(value - NX_RS_MIN) / (NX_RS_MAX - NX_RS_MIN);
}

// Source epochs and recorded-pass counts both carry a full percent byte.
enum { NX_RS_PERCENT_BITS = 8, NX_RS_PERCENT_MASK = 255 };
static inline unsigned nx_rs_percent(uint64_t packet) {
    return (unsigned)(packet & NX_RS_PERCENT_MASK);
}
static inline unsigned nx_rs_recorded_passes(unsigned recorded) {
    return recorded >> NX_RS_PERCENT_BITS;
}
#endif
