#pragma once
#include <stdatomic.h>
#include <stddef.h>

enum { UE_RETIRE_SLOTS = 16, UE_RETIRE_MAX = 32 * 1024 };
typedef struct { void *ptr; size_t bytes; } ue_retire_entry;
typedef struct { ue_retire_entry slots[UE_RETIRE_SLOTS]; unsigned next; } ue_retire_ring;

static inline int ue_retire_contains(const ue_retire_ring *r, const void *p) {
    if (!r || !p) return 0;
    for (unsigned i = 0; i < UE_RETIRE_SLOTS; ++i)
        if (r->slots[i].ptr == p) return 1;
    return 0;
}
static inline void ue_retire_dispose(ue_retire_entry *e, _Atomic size_t *held, void (*dispose)(void *)) {
    if (!e->ptr) return;
    void *p = e->ptr; size_t n = e->bytes;
    *e = (ue_retire_entry){0};
    dispose(p);
    atomic_fetch_sub(held, n);
}
static inline int ue_retire_offer(ue_retire_ring *r, _Atomic size_t *held, size_t cap,
                                 void *p, size_t n, void (*dispose)(void *)) {
    if (!r || !p || !n || n > UE_RETIRE_MAX || n > cap) return 0;
    if (ue_retire_contains(r, p)) return 1;
    ue_retire_entry *e = &r->slots[r->next % UE_RETIRE_SLOTS];
    ue_retire_dispose(e, held, dispose);
    size_t old = atomic_load(held);
    do { if (old > cap - n) return 0; }
    while (!atomic_compare_exchange_weak(held, &old, old + n));
    *e = (ue_retire_entry){p, n}; ++r->next;
    return 1;
}
static inline void ue_retire_drain(ue_retire_ring *r, _Atomic size_t *held, void (*dispose)(void *)) {
    if (!r) return;
    for (unsigned i = 0; i < UE_RETIRE_SLOTS; ++i) ue_retire_dispose(&r->slots[i], held, dispose);
    r->next = 0;
}
