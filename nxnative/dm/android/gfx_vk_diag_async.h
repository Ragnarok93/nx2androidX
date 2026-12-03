#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { VK_DIAG_ASYNC_CAP = 64, VK_DIAG_ASYNC_LINE = 1024 };
typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned head, count, writing;
    _Atomic uint64_t dropped;
    _Atomic int ready;
    void (*sink)(const char *);
    char lines[VK_DIAG_ASYNC_CAP][VK_DIAG_ASYNC_LINE];
} vk_diag_async;
#define VK_DIAG_ASYNC_INIT { .mu=PTHREAD_MUTEX_INITIALIZER, .cv=PTHREAD_COND_INITIALIZER }

// Noncritical records only. Never wait for a lock or a slow sink.
static inline void vk_diag_async_put(vk_diag_async *q, const char *line) {
    if (!atomic_load_explicit(&q->ready,memory_order_acquire)) return;
    if (pthread_mutex_trylock(&q->mu)) {
        atomic_fetch_add_explicit(&q->dropped,1,memory_order_relaxed); return;
    }
    if (q->count == VK_DIAG_ASYNC_CAP) {
        atomic_fetch_add_explicit(&q->dropped,1,memory_order_relaxed);
    } else {
        snprintf(q->lines[(q->head+q->count)%VK_DIAG_ASYNC_CAP],VK_DIAG_ASYNC_LINE,"%s",line);
        ++q->count; pthread_cond_signal(&q->cv);
    }
    pthread_mutex_unlock(&q->mu);
}
static inline void *vk_diag_async_worker(void *arg) {
    vk_diag_async *q=arg;
    for (;;) {
        char line[VK_DIAG_ASYNC_LINE];
        pthread_mutex_lock(&q->mu);
        while (!q->count && !atomic_load_explicit(&q->dropped,memory_order_relaxed))
            pthread_cond_wait(&q->cv,&q->mu);
        int have_line=q->count!=0;
        if (have_line) {
            memcpy(line,q->lines[q->head],sizeof line);
            q->head=(q->head+1)%VK_DIAG_ASYNC_CAP; --q->count;
        }
        q->writing=1;
        pthread_mutex_unlock(&q->mu);
        uint64_t lost=atomic_exchange_explicit(&q->dropped,0,memory_order_relaxed);
        if (lost) {
            char notice[96]; snprintf(notice,sizeof notice,"ASYNC_DIAG dropped=%llu",(unsigned long long)lost); q->sink(notice);
        }
        if (have_line) q->sink(line);
        pthread_mutex_lock(&q->mu); q->writing=0; pthread_cond_broadcast(&q->cv); pthread_mutex_unlock(&q->mu);
    }
    return NULL;
}
// Startup only. One immutable sink and worker for the process lifetime.
static inline int vk_diag_async_start(vk_diag_async *q,void (*sink)(const char *)) {
    if (!sink) return 0;
    pthread_mutex_lock(&q->mu);
    if (q->sink) {
        int same=q->sink==sink;
        pthread_mutex_unlock(&q->mu); return same;
    }
    pthread_t t; q->sink=sink;
    if (pthread_create(&t,NULL,vk_diag_async_worker,q)) {
        q->sink=NULL; pthread_mutex_unlock(&q->mu); return 0;
    }
    pthread_detach(t); atomic_store_explicit(&q->ready,1,memory_order_release);
    pthread_mutex_unlock(&q->mu); return 1;
}
// Export/UI thread only. Bounded wait; no producer waits on the sink.
static inline int vk_diag_async_drain(vk_diag_async *q) {
    if (!atomic_load_explicit(&q->ready,memory_order_acquire)) return 1;
    struct timespec end; if (clock_gettime(CLOCK_REALTIME,&end)) return 0;
    end.tv_nsec+=100000000L; if(end.tv_nsec>=1000000000L){++end.tv_sec;end.tv_nsec-=1000000000L;}
    if(pthread_mutex_trylock(&q->mu)) return 0;
    while(q->count||q->writing||atomic_load_explicit(&q->dropped,memory_order_relaxed)) {
        // A contended producer can drop the last record without signalling.
        // Wake the worker to report the loss, even with an empty data queue.
        if (!q->writing) pthread_cond_broadcast(&q->cv);
        if(pthread_cond_timedwait(&q->cv,&q->mu,&end)) {pthread_mutex_unlock(&q->mu);return 0;}
    }
    pthread_mutex_unlock(&q->mu);return 1;
}
