#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include "gfx_vk_adpf_threads.h"

enum { DM_ADPF_SCAN_TASKS=512 };
typedef struct {
    uint64_t epoch;
    int64_t at;
    int count;
    dm_adpf_task rows[DM_ADPF_SCAN_TASKS];
} dm_adpf_scan_sample;
typedef struct {
    pthread_mutex_t mu;
    _Atomic int online, requested, ready;
    dm_adpf_scan_sample sample;
} dm_adpf_scan_mailbox;
#define DM_ADPF_SCAN_INIT {.mu=PTHREAD_MUTEX_INITIALIZER}
static inline void dm_adpf_scan_online(dm_adpf_scan_mailbox *m) {
    atomic_store_explicit(&m->online,1,memory_order_release);
}
static inline int dm_adpf_scan_request(dm_adpf_scan_mailbox *m) {
    if (!atomic_load_explicit(&m->online,memory_order_acquire)) return 0;
    atomic_store_explicit(&m->requested,1,memory_order_release);
    return 1;
}
static inline int dm_adpf_scan_claim(dm_adpf_scan_mailbox *m) {
    return atomic_exchange_explicit(&m->requested,0,memory_order_acq_rel);
}
static inline void dm_adpf_scan_publish(dm_adpf_scan_mailbox *m,const dm_adpf_scan_sample *s) {
    if (s->count<=0 || s->count>DM_ADPF_SCAN_TASKS || (s->epoch&1u) || s->at<=0) return;
    pthread_mutex_lock(&m->mu);
    m->sample.epoch=s->epoch;m->sample.at=s->at;m->sample.count=s->count;
    memcpy(m->sample.rows,s->rows,(size_t)s->count*sizeof s->rows[0]);
    atomic_store_explicit(&m->ready,1,memory_order_release);
    pthread_mutex_unlock(&m->mu);
}
static inline int dm_adpf_scan_take(dm_adpf_scan_mailbox *m,dm_adpf_scan_sample *out) {
    if (!atomic_load_explicit(&m->ready,memory_order_acquire) || pthread_mutex_trylock(&m->mu)) return 0;
    int ready=atomic_load_explicit(&m->ready,memory_order_relaxed);
    if (ready) {
        out->epoch=m->sample.epoch;out->at=m->sample.at;out->count=m->sample.count;
        memcpy(out->rows,m->sample.rows,(size_t)out->count*sizeof out->rows[0]);
        atomic_store_explicit(&m->ready,0,memory_order_relaxed);
    }
    pthread_mutex_unlock(&m->mu);
    return ready;
}
