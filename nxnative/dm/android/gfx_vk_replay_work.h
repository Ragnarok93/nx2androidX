#pragma once
#include <pthread.h>
#include <stdint.h>

// One source ticket per actual replay present boundary, independent of the
// guest's asynchronously advanced diagnostics frame counter.
enum { VK_REPLAY_WORK_SLOTS=64 };
typedef struct {
    uint64_t ticket, ns, cpu_ns, active_cpu_ns, last_serial;
    unsigned pending, submits;
    int closed, invalid, cpu_known, active_cpu_known, bound;
} vk_replay_work_slot;
typedef struct {
    uint64_t last_serial, recent_ns;
    unsigned pending, submits;
} vk_replay_dependency;
typedef struct {
    pthread_mutex_t mu;
    uint64_t current;
    vk_replay_work_slot slots[VK_REPLAY_WORK_SLOTS];
} vk_replay_work;
#define VK_REPLAY_WORK_INIT {.mu=PTHREAD_MUTEX_INITIALIZER,.current=1}
static inline vk_replay_work_slot *vk_replay_work_open(vk_replay_work *w,uint64_t t) {
    vk_replay_work_slot *s=&w->slots[t%VK_REPLAY_WORK_SLOTS];
    if(s->ticket!=t)*s=(vk_replay_work_slot){.ticket=t};
    return s;
}
static inline uint64_t vk_replay_work_current(vk_replay_work *w) {
    pthread_mutex_lock(&w->mu);
    uint64_t t=w->current;
    pthread_mutex_unlock(&w->mu);
    return t;
}
static inline uint64_t vk_replay_work_submit_at(vk_replay_work *w, uint64_t serial) {
    pthread_mutex_lock(&w->mu);
    uint64_t t=w->current;
    vk_replay_work_slot *s=vk_replay_work_open(w,t);
    if(s->pending==~0u||s->submits==~0u||s->closed)s->invalid=1;
    else {
        ++s->pending;
        ++s->submits;
        s->last_serial = serial;
    }
    pthread_mutex_unlock(&w->mu);
    return t;
}
static inline uint64_t vk_replay_work_submit(vk_replay_work *w) {
    return vk_replay_work_submit_at(w, 0);
}
static inline vk_replay_dependency vk_replay_work_dependency(vk_replay_work *w, uint64_t ticket) {
    vk_replay_dependency dependency = {0};
    if (!ticket) return dependency;
    pthread_mutex_lock(&w->mu);
    const vk_replay_work_slot *slot = &w->slots[ticket % VK_REPLAY_WORK_SLOTS];
    if (slot->ticket == ticket && slot->closed && slot->bound && slot->last_serial) {
        dependency.last_serial = slot->last_serial;
        dependency.pending = slot->pending;
        dependency.submits = slot->submits;
        for (uint64_t age = 1; age <= 4 && age < ticket; ++age) {
            uint64_t past_ticket = ticket - age;
            const vk_replay_work_slot *past = &w->slots[past_ticket % VK_REPLAY_WORK_SLOTS];
            if (past->ticket == past_ticket && past->closed && past->bound && !past->invalid &&
                !past->pending && past->submits && past->ns) {
                dependency.recent_ns = past->ns;
                break;
            }
        }
    }
    pthread_mutex_unlock(&w->mu);
    return dependency;
}
static inline void vk_replay_work_complete(vk_replay_work *w,uint64_t t,uint64_t ns,int valid) {
    if(!t)return;
    pthread_mutex_lock(&w->mu);
    vk_replay_work_slot *s=&w->slots[t%VK_REPLAY_WORK_SLOTS];
    if(s->ticket==t&&s->pending) {
        --s->pending;
        if(!valid||ns>UINT64_MAX-s->ns)s->invalid=1;
        else s->ns+=ns;
    }
    pthread_mutex_unlock(&w->mu);
}
static inline void vk_replay_work_close_cpu(vk_replay_work *w,uint64_t t,int replay,uint64_t cpu_ns,int cpu_known,uint64_t active_cpu_ns,int active_cpu_known) {
    pthread_mutex_lock(&w->mu);
    // Stale boundaries cannot rewind ticket allocation or reopen a reused slot.
    if(t<w->current || t==UINT64_MAX) {
        pthread_mutex_unlock(&w->mu);
        return;
    }
    if(w->current!=t) {
        vk_replay_work_open(w,w->current)->invalid=1;
        // Unexpected ticket ordering must never publish a guessed mapping.
        replay=0;
    }
    vk_replay_work_slot *s=vk_replay_work_open(w,t);
    s->closed=1;
    s->bound=replay;
    s->cpu_known=replay&&cpu_known;
    s->cpu_ns=s->cpu_known?cpu_ns:0;
    s->active_cpu_known=replay&&active_cpu_known;
    s->active_cpu_ns=s->active_cpu_known?active_cpu_ns:0;
    if(!replay)s->invalid=1;
    w->current=t+1;
    pthread_mutex_unlock(&w->mu);
}
static inline void vk_replay_work_close_sample(vk_replay_work *w,uint64_t t,int replay,uint64_t cpu_ns,int cpu_known) {
    vk_replay_work_close_cpu(w,t,replay,cpu_ns,cpu_known,0,0);
}
static inline int vk_replay_work_active_cpu_ns(vk_replay_work *w,uint64_t t,uint64_t *ns) {
    *ns=0;if(!t)return 0;
    pthread_mutex_lock(&w->mu);
    const vk_replay_work_slot *s=&w->slots[t%VK_REPLAY_WORK_SLOTS];
    int known=s->ticket==t&&s->closed&&s->active_cpu_known;
    if(known)*ns=s->active_cpu_ns;
    pthread_mutex_unlock(&w->mu);return known;
}
static inline void vk_replay_work_close(vk_replay_work *w,uint64_t t,int replay) {
    vk_replay_work_close_sample(w,t,replay,0,0);
}
enum { VK_REPLAY_LOAD_CPU=1, VK_REPLAY_LOAD_GPU=2 };
static inline uint32_t vk_replay_work_us(uint64_t ns) {
    uint64_t us=ns/1000;
    return us>UINT32_MAX?UINT32_MAX:(uint32_t)us;
}
// Independent validity bits: a missing GPU query cannot replace a known CPU
// interval, and a later queued source cannot supply either value.
static inline unsigned vk_replay_work_load_us(vk_replay_work *w,uint64_t t,uint32_t *cpu,uint32_t *gpu) {
    *cpu=*gpu=0;
    if(!t)return 0;
    unsigned known=0;
    pthread_mutex_lock(&w->mu);
    const vk_replay_work_slot *s=&w->slots[t%VK_REPLAY_WORK_SLOTS];
    if(s->ticket==t&&s->closed){
        if(s->cpu_known){*cpu=vk_replay_work_us(s->cpu_ns);known|=VK_REPLAY_LOAD_CPU;}
        if(!s->invalid&&!s->pending&&s->submits){*gpu=vk_replay_work_us(s->ns);known|=VK_REPLAY_LOAD_GPU;}
    }
    pthread_mutex_unlock(&w->mu);
    return known;
}
static inline double vk_replay_work_ms(vk_replay_work *w,uint64_t t) {
    if(!t)return -1;
    pthread_mutex_lock(&w->mu);
    vk_replay_work_slot *s=&w->slots[t%VK_REPLAY_WORK_SLOTS];
    double ms=s->ticket==t&&s->closed&&!s->invalid&&!s->pending&&s->submits?s->ns/1e6:-1;
    pthread_mutex_unlock(&w->mu);
    return ms;
}
