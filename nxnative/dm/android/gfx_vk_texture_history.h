#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
// All operations are under the registration mutex. A version registered at
// queued sequence S is first visible to job S+1. Old versions are ascending.
typedef struct { tex_t t; view_t v; uint8_t ok, has_v; uint64_t seq; } treg_ver;
typedef struct treg_t { treg_ver cur; treg_ver *old; size_t nold, cap; int initialized; struct treg_t *next; } treg_t;
static inline int treg_replace(treg_t *r, const tex_t *t, const view_t *v,
                               uint64_t seq, uint64_t done, uint64_t *bytes) {
    if (r->initialized && seq < r->cur.seq) return 0;
    size_t drop = 0;
    while (drop < r->nold) {
        uint64_t end = drop + 1 < r->nold ? r->old[drop+1].seq : r->cur.seq;
        if (end > done) break;
        ++drop;
    }
    if (drop) {
        r->nold -= drop;
        memmove(r->old, r->old + drop, r->nold * sizeof *r->old);
    }
    // Repeated registrations between two enqueues are one visible version.
    // Keep tombstones too: a job in an unregistered interval must see absence.
    if (r->initialized && seq > r->cur.seq && seq > done) {
        if (r->nold == r->cap) {
            if (r->cap > SIZE_MAX / 2 / sizeof *r->old) return 0;
            size_t cap = r->cap ? r->cap * 2 : 2;
            treg_ver *p = realloc(r->old, cap * sizeof *p);
            if (!p) return 0;
            *bytes += (cap - r->cap) * sizeof *p;
            r->old = p; r->cap = cap;
        }
        r->old[r->nold++] = r->cur;
    } else if (!r->nold && r->cap && seq <= done) {
        *bytes -= r->cap * sizeof *r->old;
        free(r->old); r->old = NULL; r->cap = 0;
    }
    r->cur = (treg_ver){.ok=t!=NULL,.has_v=v!=NULL,.seq=seq};
    if (t) r->cur.t = *t;
    if (v) r->cur.v = *v;
    r->initialized = 1;
    return 1;
}
static inline const treg_ver *treg_resolve(const treg_t *r, uint64_t job) {
    if (!r || !r->initialized) return NULL;
    if (!job || r->cur.seq < job) return &r->cur;
    for (size_t i=r->nold; i; --i)
        if (r->old[i-1].seq < job) return &r->old[i-1];
    return NULL; // never substitute a version registered after the job
}
// Only entries with allocated history are queued. Sparse registry pages are
// stable for the process lifetime, and all queue operations hold g_rmu.
static inline void treg_track(treg_t **tail, treg_t *r) {
    if (!r->cap || r->next) return;
    r->next = *tail ? (*tail)->next : r;
    if (*tail) (*tail)->next = r;
    *tail = r;
}
static inline void treg_sweep(treg_t **tail, uint64_t done, unsigned budget, uint64_t *bytes) {
    treg_t *last = *tail;
    while (*tail && budget--) {
        treg_t *r = (*tail)->next;
        int stop = r == last;
        if (r == *tail) *tail = NULL;
        else (*tail)->next = r->next;
        r->next = NULL;
        // All old intervals end at or before the current registration's
        // sequence. Pending jobs still need them until that sequence retires.
        if (r->cap && (!r->nold || r->cur.seq <= done)) {
            *bytes -= r->cap * sizeof *r->old;
            free(r->old); r->old = NULL; r->nold = r->cap = 0;
        }
        treg_track(tail,r);
        if (stop) break; // at most one pass, even if nothing can retire
    }
}
