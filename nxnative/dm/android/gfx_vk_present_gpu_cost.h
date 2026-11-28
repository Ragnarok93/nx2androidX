#pragma once
#include <stdint.h>
#include <math.h>
#include <string.h>

// Present-owner scalar ledger. A slot is registered only after a successful
// queue submission, and retired only after its existing fence is signalled.
// A generated output belongs to its source batch, not to FPS ticket zero.
enum { DM_PRESENT_GPU_SLOTS=8, DM_PRESENT_GPU_ROWS=64 };
typedef struct {uint64_t ticket,ns;unsigned submitted,pending;int closed,invalid;} dm_present_gpu_row;
typedef struct {
    uint64_t batch,slot_ticket[DM_PRESENT_GPU_SLOTS];
    dm_present_gpu_row rows[DM_PRESENT_GPU_ROWS];
} dm_present_gpu_cost;
static inline void dm_present_gpu_clear(dm_present_gpu_cost *c){memset(c,0,sizeof *c);}
static inline void dm_present_gpu_begin(dm_present_gpu_cost *c,uint64_t t){
    if(c->batch){
        dm_present_gpu_row *old=&c->rows[c->batch%DM_PRESENT_GPU_ROWS];
        if(old->ticket==c->batch){old->closed=1;old->invalid=1;}
    }
    c->batch=t;
    if(t)c->rows[t%DM_PRESENT_GPU_ROWS]=(dm_present_gpu_row){.ticket=t};
}
static inline int dm_present_gpu_submit(dm_present_gpu_cost *c,unsigned slot){
    if(!c->batch)return 0;
    dm_present_gpu_row *r=&c->rows[c->batch%DM_PRESENT_GPU_ROWS];
    if(r->ticket!=c->batch||r->closed)return 0;
    if(slot>=DM_PRESENT_GPU_SLOTS||c->slot_ticket[slot]||r->pending>=4||r->submitted>=4){r->invalid=1;return 0;}
    c->slot_ticket[slot]=r->ticket;++r->submitted;++r->pending;return 1;
}
static inline uint64_t dm_present_gpu_retire(dm_present_gpu_cost *c,unsigned slot,uint64_t ns,int valid){
    if(slot>=DM_PRESENT_GPU_SLOTS||!c->slot_ticket[slot])return 0;
    uint64_t t=c->slot_ticket[slot];c->slot_ticket[slot]=0;
    dm_present_gpu_row *r=&c->rows[t%DM_PRESENT_GPU_ROWS];
    if(r->ticket!=t||!r->pending)return 0;
    --r->pending;
    if(!valid||ns>UINT64_MAX-r->ns)r->invalid=1;else r->ns+=ns;
    return t;
}
static inline void dm_present_gpu_close(dm_present_gpu_cost *c,uint64_t t){
    if(!t||c->batch!=t)return;
    dm_present_gpu_row *r=&c->rows[t%DM_PRESENT_GPU_ROWS];
    if(r->ticket==t)r->closed=1;
    c->batch=0;
}
static inline double dm_present_gpu_ms(const dm_present_gpu_cost *c,uint64_t t){
    if(!t)return NAN;
    const dm_present_gpu_row *r=&c->rows[t%DM_PRESENT_GPU_ROWS];
    if(r->ticket!=t||!r->closed||r->invalid||r->pending||!r->submitted)return NAN;
    return r->ns/1e6;
}
