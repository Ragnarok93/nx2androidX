#pragma once
#include <stdint.h>

// Caller owns the reuse-cache or pool-note mutex. Counts are per window;
// a miss is not an allocation failure, and a rejection is not a GPU wait.
typedef struct {
    uint64_t hit, empty, size_miss, fence_blocked;
    uint64_t admitted, budget_zero, entry_limit, capacity, evicted;
} vk_pool_reuse_observation;
static inline void vk_pool_observe_take(vk_pool_reuse_observation *o,
        int hit, int entries, int same_size) {
    if (hit) ++o->hit;
    else if (!entries) ++o->empty;
    else if (same_size) ++o->fence_blocked;
    else ++o->size_miss;
}
static inline void vk_pool_observe_put(vk_pool_reuse_observation *o,
        uint64_t budget, uint64_t size, int kept, int evicted) {
    if (!budget) ++o->budget_zero;
    else if (size > budget / 4) ++o->entry_limit;
    else if (!kept) ++o->capacity;
    else ++o->admitted;
    if (evicted) ++o->evicted;
}
// Buckets represent logical chunk sizes, not physical allocation bytes.
enum { VK_POOL_OBS_CLASSES = 5 };
static inline unsigned vk_pool_observe_class(uint64_t size) {
    if (size <= (256ull << 10)) return 0;
    if (size <= (1ull << 20)) return 1;
    if (size <= (4ull << 20)) return 2;
    if (size <= (16ull << 20)) return 3;
    return 4;
}
