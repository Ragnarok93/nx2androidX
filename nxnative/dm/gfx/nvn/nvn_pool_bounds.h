#pragma once
#include <stdint.h>

// A signed offset and unsigned length must fit without computing a wrapping end.
static inline int nvn_pool_range_fits(int64_t off, uint64_t size, uint64_t limit) {
    return off >= 0 && (uint64_t)off <= limit && size <= limit - (uint64_t)off;
}
