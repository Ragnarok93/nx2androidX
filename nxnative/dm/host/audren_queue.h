#ifndef DM_AUDREN_QUEUE_H
#define DM_AUDREN_QUEUE_H
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

enum { AUDREN_CQ = 4, AUDREN_FRAME_MAX = 1024 };
typedef struct { int16_t pcm[AUDREN_FRAME_MAX * 2]; int n; } audren_frame;
typedef struct {
    audren_frame slots[AUDREN_CQ];
    _Atomic uint32_t head, tail;
} audren_queue;

// All mutations and slot access require the owner's ordering mutex. Count is
// also used for approximate telemetry and wait predicates outside that mutex.
static inline uint32_t audren_queue_count(const audren_queue *q) {
    uint32_t head = atomic_load(&q->head);
    return atomic_load(&q->tail) - head;
}
static inline audren_frame *audren_queue_prepare(audren_queue *q, uint32_t *ticket) {
    uint32_t tail = atomic_load(&q->tail);
    if (tail - atomic_load(&q->head) >= AUDREN_CQ) return NULL;
    *ticket = tail;
    audren_frame *f = &q->slots[tail % AUDREN_CQ];
    f->n = 0; // a failed render leaves a silent frame, never old PCM
    return f;
}
static inline void audren_queue_commit(audren_queue *q, uint32_t ticket) {
    atomic_store(&q->tail, ticket + 1);
}
static inline int audren_queue_pop(audren_queue *q, void *dst, int *n) {
    uint32_t head = atomic_load(&q->head);
    if (head == atomic_load(&q->tail)) return 0;
    const audren_frame *f = &q->slots[head % AUDREN_CQ];
    *n = f->n;
    if (*n) memcpy(dst, f->pcm, (size_t)*n * 4);
    atomic_store(&q->head, head + 1);
    return 1;
}
#endif
