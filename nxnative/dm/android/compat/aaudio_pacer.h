// AAudio may split one mixer request into several immediate 5 ms callbacks.
// Replaying a 40 ms batch against four 5 ms guest buffers gave 50% zero
// padding and halved the rate of guest releases. Keep those releases paced
// and let the mixer read ahead from a bounded queue of already rendered PCM.
#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

enum { PACE_SLOTS = 32, PACE_MARGIN = 3, PACE_NS = 5000000 };

typedef struct {
    uint64_t last_ns;
    uint32_t frames, peak, repeats;
} audio_batch;

// Some system routes report the small client burst even when the mixer
// batches callbacks. Ignore isolated startup fills and scheduling hiccups.
static inline uint32_t audio_batch_observe(audio_batch *b, uint64_t now, uint32_t n, uint32_t quantum) {
    if (b->frames && now - b->last_ns >= PACE_NS / 2) {
        if (b->frames > quantum) {
            if (b->repeats < 3) b->repeats++;
            if (b->frames > b->peak) b->peak = b->frames;
        } else if (b->repeats) {
            if (!--b->repeats) b->peak = 0;
        }
        b->frames = 0;
    }
    b->last_ns = now;
    if (n <= UINT32_MAX - b->frames) b->frames += n;
    return b->repeats >= 3 ? b->peak : 0;
}

typedef struct {
    uint32_t quantum, stride, capacity;
    _Atomic uint32_t goal;
    _Atomic uint64_t read, written, missing;
    int primed;    // callback only
    uint8_t *pcm;
} audio_fifo;

static inline uint32_t audio_prefill(uint32_t quantum, uint32_t burst) {
    uint32_t blocks = burst ? (burst - 1) / quantum + 1 : 1;
    if (blocks > PACE_SLOTS - PACE_MARGIN - 2) blocks = PACE_SLOTS - PACE_MARGIN - 2;
    return (blocks + PACE_MARGIN) * quantum;
}

// Single reader (AAudio). The writer always publishes one whole quantum.
// The reader may split it, cross the end of storage or drain several at once.
static inline void audio_fifo_read(audio_fifo *q, void *dst, uint32_t frames) {
    uint64_t r = atomic_load_explicit(&q->read, memory_order_relaxed);
    uint32_t ready = (uint32_t)(atomic_load_explicit(&q->written, memory_order_acquire) - r);
    uint32_t goal = atomic_load_explicit(&q->goal, memory_order_relaxed);
    // After a glitch, resume as soon as two blocks are available. Waiting
    // for a full startup prefill here turns a single late block into a long gap.
    if (!q->primed && ready < (r ? 2 * q->quantum : goal)) {
        if (r) atomic_fetch_add_explicit(&q->missing, frames, memory_order_relaxed);
        memset(dst, 0, (size_t)frames * q->stride);
        return;
    }
    uint32_t count = ready < frames ? ready : frames;
    uint32_t pos = (uint32_t)(r % q->capacity);
    uint32_t first = count < q->capacity - pos ? count : q->capacity - pos;
    size_t bytes = (size_t)first * q->stride;
    memcpy(dst, q->pcm + (size_t)pos * q->stride, bytes);
    if (count > first) memcpy((uint8_t *)dst + bytes, q->pcm, (size_t)(count - first) * q->stride);
    atomic_store_explicit(&q->read, r + count, memory_order_release);
    q->primed = count == frames;
    if (!q->primed) {
        // Re-prime after a larger-than-advertised request. Never block the
        // mixer, replay old samples or let a stalled route grow the queue.
        memset((uint8_t *)dst + (size_t)count * q->stride, 0, (size_t)(frames - count) * q->stride);
        atomic_fetch_add_explicit(&q->missing, frames - count, memory_order_relaxed);
        uint32_t larger = audio_prefill(q->quantum, frames);
        if (larger < goal + 2 * q->quantum) larger = goal + 2 * q->quantum;
        uint32_t max = q->capacity - 2 * q->quantum;
        atomic_store_explicit(&q->goal, larger < max ? larger : max, memory_order_relaxed);
    }
}
