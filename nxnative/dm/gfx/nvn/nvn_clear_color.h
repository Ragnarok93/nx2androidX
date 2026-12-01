#pragma once
#include <stdint.h>

// Internal command payload: Android retains all 32-bit integer clear values
// exactly. Preserve the existing Metal command representation.
#ifdef __ANDROID__
typedef struct { int32_t index, mask; double rgba[4]; } p_clear_color;
#else
typedef struct { int32_t index, mask; float rgba[4]; } p_clear_color;
#endif

// Defined conversion even for mismatched clear overloads, NaN and infinity.
static inline uint32_t nvn_clear_u32(double v) {
    if (!(v > 0)) return 0;
    if (v >= UINT32_MAX) return UINT32_MAX;
    return (uint32_t)v;
}
static inline int32_t nvn_clear_i32(double v) {
    if (!(v == v)) return 0;
    if (v >= INT32_MAX) return INT32_MAX;
    if (v <= INT32_MIN) return INT32_MIN;
    return (int32_t)v;
}
