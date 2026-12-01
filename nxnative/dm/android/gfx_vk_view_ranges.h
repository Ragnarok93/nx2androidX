#pragma once
#include <stdint.h>

// Preserve the existing clamp-to-last and zero-count means remainder policy,
// without overflowing base + count or underflowing an empty image range.
static inline int vk_view_clamp_range(uint32_t total, uint32_t *base, uint32_t *count) {
    if (!total) return 0;
    if (*base >= total) *base = total - 1;
    uint32_t remaining = total - *base;
    if (!*count || *count > remaining) *count = remaining;
    return 1;
}
static inline uint32_t vk_view_mip_extent(uint32_t extent, uint32_t level) {
    uint32_t n = level < 32 ? extent >> level : 0;
    return n ? n : 1;
}
