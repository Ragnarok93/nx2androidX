#pragma once
#include <stddef.h>
#include <stdint.h>
/* Wwise recovers the span header by masking an interior pointer to 64 KiB. */
static inline size_t ue_malloc_alignment(size_t n, uint32_t a) {
    if (a && (a & (a - 1))) return 0;
    size_t minimum = n >= 0x10000 ? 0x10000 : 16;
    return a > minimum ? a : minimum;
}
