#ifndef NX2A_VK_RETIRE_QUEUE_H
#define NX2A_VK_RETIRE_QUEUE_H
#include <stdint.h>
#include <stddef.h>

// Single ordered queue protected by the caller's mutex. An open submission
// reserves its fence before recording; idle frees inherit that same fence.
// No dependency on reusable command-buffer slots or on the next submit.
typedef struct vk_retire_entry {
    struct vk_retire_entry *next;
    uint64_t fence;
    uint64_t pool_bytes;
    int kind;
    void *a, *b;
} vk_retire_entry;
typedef struct {
    vk_retire_entry *head, *tail;
    uint64_t fence;
} vk_retire_queue;
static inline void vk_retire_begin(vk_retire_queue *q, uint64_t fence) {
    q->fence = fence;
}
static inline void vk_retire_push(vk_retire_queue *q, vk_retire_entry *e) {
    e->fence = q->fence;
    e->next = NULL;
    if (q->tail) q->tail->next = e; else q->head = e;
    q->tail = e;
}
static inline vk_retire_entry *vk_retire_pop(vk_retire_queue *q, uint64_t done) {
    vk_retire_entry *e = q->head;
    if (!e || e->fence > done) return NULL;
    q->head = e->next;
    if (!q->head) q->tail = NULL;
    e->next = NULL;
    return e;
}
// Detach only an eligible FIFO prefix, bounded to limit entries. The
// caller holds the queue mutex; destruction must run after unlocking.
static inline vk_retire_entry *vk_retire_pop_prefix(vk_retire_queue *q,uint64_t done,unsigned limit) {
    vk_retire_entry *first=q->head;
    if (!limit || !first || first->fence>done) return NULL;
    vk_retire_entry *last=first;
    while (--limit && last->next && last->next->fence<=done) last=last->next;
    q->head=last->next;
    if (!q->head) q->tail=NULL;
    last->next=NULL;
    return first;
}
#endif
