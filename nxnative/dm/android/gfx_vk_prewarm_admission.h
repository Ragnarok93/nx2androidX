#pragma once
#include <pthread.h>
#include <stdint.h>

typedef struct {
    uint64_t admitted, active, demand, quiet, stale;
} vk_prewarm_window;

// Shared graphics/compute speculative admission. The gate never owns a
// pipeline or Vulkan lock; its critical sections only update scalar state.
typedef struct {
    pthread_mutex_t mu;
    uint64_t ticket, epoch, sampled_ns, demand_until;
    unsigned quiet, demand, busy;
    vk_prewarm_window window;
} vk_prewarm_admission;
#define VK_PREWARM_ADMISSION_INIT { .mu=PTHREAD_MUTEX_INITIALIZER }

static inline void vk_prewarm_source(vk_prewarm_admission *g,uint64_t ticket,
        uint64_t epoch,uint64_t now,int stressed) {
    if(!ticket||(epoch&1u))return;
    pthread_mutex_lock(&g->mu);
    if(ticket>g->ticket&&epoch>=g->epoch){
        if(epoch!=g->epoch||ticket-g->ticket!=1||now<g->sampled_ns||
            now-g->sampled_ns>UINT64_C(250000000)||stressed)g->quiet=0;
        if(!stressed&&g->quiet<12)++g->quiet;
        g->ticket=ticket;g->epoch=epoch;g->sampled_ns=now;
    }
    pthread_mutex_unlock(&g->mu);
}
static inline void vk_prewarm_demand_begin(vk_prewarm_admission *g) {
    pthread_mutex_lock(&g->mu);++g->demand;pthread_mutex_unlock(&g->mu);
}
static inline void vk_prewarm_demand_end(vk_prewarm_admission *g,uint64_t now) {
    pthread_mutex_lock(&g->mu);
    if(g->demand)--g->demand;
    uint64_t until=now>UINT64_MAX-UINT64_C(500000000)?UINT64_MAX:now+UINT64_C(500000000);
    if(until>g->demand_until)g->demand_until=until;
    pthread_mutex_unlock(&g->mu);
}
static inline int vk_prewarm_try(vk_prewarm_admission *g,uint64_t now,uint64_t epoch) {
    if((epoch&1u)||pthread_mutex_trylock(&g->mu))return 0;
    int ok = 0;
    if (g->busy) ++g->window.active;
    else if (g->demand || now<g->demand_until) ++g->window.demand;
    else if (g->ticket && (epoch!=g->epoch || now<g->sampled_ns ||
             now-g->sampled_ns>UINT64_C(250000000))) ++g->window.stale;
    else if (g->ticket && g->quiet<12) ++g->window.quiet;
    else {
        ++g->window.admitted;
        g->busy=1;
        ok=1;
    }
    pthread_mutex_unlock(&g->mu);
    return ok;
}
static inline vk_prewarm_window vk_prewarm_take_window(vk_prewarm_admission *g) {
    pthread_mutex_lock(&g->mu);
    vk_prewarm_window window=g->window;
    g->window=(vk_prewarm_window){0};
    pthread_mutex_unlock(&g->mu);
    return window;
}
static inline void vk_prewarm_release(vk_prewarm_admission *g) {
    pthread_mutex_lock(&g->mu);g->busy=0;pthread_mutex_unlock(&g->mu);
}
