#pragma once
#include <stdint.h>

// A virtual reservation is not a physical allocation. Preserve requests that
// can fit the full alias window; only reduce demonstrably oversized requests.
// Allow for the unpatched SDK's 1 GiB node area, known/mapped high-water
// marks, 1 GiB placement alignment, and 256 MiB for later SDK reservations.
static inline uint64_t ue_region_cap(uint64_t request, uint64_t alias_base,
                                      uint64_t alias_cap, uint64_t reserved_top,
                                      uint64_t mapped_top) {
    const uint64_t align = 1ull << 30, slack = 1ull << 28, step = 1ull << 25;
    if (request <= alias_cap) return request;
    uint64_t reach = align;
    if (reserved_top > reach) reach = reserved_top;
    if (mapped_top > reach) reach = mapped_top;
    if (reach >= alias_cap) return request;
    uint64_t pad = (-(alias_base + reach)) & (align - 1);
    if (pad > alias_cap - reach) return request;
    reach += pad;
    if (alias_cap - reach <= slack) return request;
    uint64_t room = (alias_cap - reach - slack) & ~(step - 1);
    return room ? room : request;
}
