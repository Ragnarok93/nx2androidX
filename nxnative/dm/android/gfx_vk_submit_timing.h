#pragma once
#include <stdint.h>

// Caller serializes updates and snapshots with the Vulkan queue mutex.
// Times are CPU wall intervals, not GPU execution times.
typedef struct {
    uint64_t calls, cbs, lock_ns, driver_ns, max_lock_ns, max_driver_ns;
} vk_submit_timing;

static inline void vk_submit_timing_add(vk_submit_timing *s, uint64_t start,
        uint64_t locked, uint64_t end, uint32_t cbs) {
    if (locked < start || end < locked) return;
    uint64_t lock=locked-start, driver=end-locked;
    ++s->calls; s->cbs+=cbs; s->lock_ns+=lock; s->driver_ns+=driver;
    if (lock>s->max_lock_ns) s->max_lock_ns=lock;
    if (driver>s->max_driver_ns) s->max_driver_ns=driver;
}

static inline vk_submit_timing vk_submit_timing_take(vk_submit_timing *s) {
    vk_submit_timing snapshot=*s;
    *s=(vk_submit_timing){0};
    return snapshot;
}
