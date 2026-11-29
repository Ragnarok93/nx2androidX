#pragma once
#include <stdint.h>

// Only a complete, bounded GEngine/float/one-bit flag tuple is usable.
static inline int ue_fixed_metadata_valid(uint64_t ptr, uint64_t field, uint64_t flag,
                                         uint64_t data, uint64_t end) {
    uint64_t byte = flag >> 8, mask = flag & 255;
    return ptr && ptr >= data && ptr <= end && end - ptr >= 8 && !(ptr & 7) &&
           field && field < 0x4000 && !(field & 3) &&
           byte && byte < 0x4000 && !(byte >= field && byte < field + 4) &&
           mask && !(mask & (mask - 1));
}
static inline int ue_fixed_should_write(uint8_t flags, uint8_t mask, float current, int target) {
    // Never toggle the flag or zero FixedFrameRate; the engine divides by it.
    return (target == 30 || target == 40 || target == 60) && (flags & mask) &&
           current >= 10.0f && current <= 120.0f && current != (float)target;
}
