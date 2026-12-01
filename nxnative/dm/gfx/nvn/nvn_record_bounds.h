#ifndef NVN_RECORD_BOUNDS_H
#define NVN_RECORD_BOUNDS_H
#include <stdint.h>

#define NVN_RECORD_CAP (1u << 30)
#define NVN_RECORD_CHUNK (256u << 10)
#define NVN_RECORD_PAGE (4u << 10)

// Align the private command record, including its required trailing JUMP
// reserve, before any pointer arithmetic or allocation. Never wrap a u32.
static inline int nvn_record_size(uint32_t size, uint32_t keep,
                                  uint32_t *aligned, uint32_t *need) {
    uint64_t bytes = ((uint64_t)size + 7u) & ~7ull;
    if (size < 8 || bytes + keep > NVN_RECORD_CAP) return 0;
    *aligned = (uint32_t)bytes;
    *need = (uint32_t)(bytes + keep);
    return 1;
}

// Keep normal power-of-two segments; a single oversized record must fit
// in its entirety, not be truncated to the usual 256 KiB chunk.
static inline uint32_t nvn_record_segment(uint32_t initial, uint32_t need) {
    if (!initial || initial > NVN_RECORD_CHUNK || !need || need > NVN_RECORD_CAP) return 0;
    if (need > NVN_RECORD_CHUNK)
        return (need + NVN_RECORD_PAGE - 1) & ~(NVN_RECORD_PAGE - 1);
    while (initial < need) initial <<= 1;
    return initial;
}

static inline int nvn_record_fits(const void *cur, const void *end, uint32_t need) {
    uintptr_t lo = (uintptr_t)cur, hi = (uintptr_t)end;
    return lo && hi >= lo && hi - lo >= need;
}
#endif
