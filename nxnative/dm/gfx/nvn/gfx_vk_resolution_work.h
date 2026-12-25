// Estimate transfer cost from prior draws. This hint cannot authorize
// physical ownership or bypass any attachment, format or shader checks.
#ifndef NX_RS_WORK_H
#define NX_RS_WORK_H
#include <stdint.h>
#include <stddef.h>
typedef struct {
    uint64_t key,frame;
    unsigned peak,prior;
} nx_rs_pass_history;
typedef struct {
    nx_rs_pass_history history[512];
    uint64_t frame;
    unsigned peak,previous;
    nx_rs_pass_history *pending;
} nx_rs_work;
static inline void nx_rs_work_frame(nx_rs_work *w,uint64_t frame) {
    if (frame==w->frame) return;
    w->previous=frame==w->frame+1?w->peak:0;
    w->frame=frame;
    w->peak=0;
    w->pending=NULL;
}
static inline int nx_rs_work_admit(nx_rs_work *w,uint64_t key,unsigned pct,unsigned loads) {
    key^=key>>32;
    key*=UINT64_C(0x9e3779b97f4a7c15);
    nx_rs_pass_history *p=&w->history[key>>55];
    if (p->key!=key || w->frame-p->frame>1)
        *p=(nx_rs_pass_history){.key=key,.frame=w->frame};
    if (p->frame!=w->frame) {
        p->prior=p->peak;
        p->peak=0;
        p->frame=w->frame;
    }
    w->pending=p;
    // Keep the main scene even in games that use very few draws. Avoid
    // downsampling a nearly idle LOAD pass and upsampling it back again.
    // Cold or changed passes always get a chance to scale.
    unsigned floor=loads>=3 ? 32 : 8;
    return pct>=100 || !loads || !p->prior || p->prior>=floor ||
        p->prior>=w->previous;
}
static inline void nx_rs_work_end(nx_rs_work *w,uint64_t draws,int scaled) {
    nx_rs_pass_history *p=w->pending;
    if (!p) return;
    unsigned n=draws>UINT32_MAX?UINT32_MAX:(unsigned)draws;
    if (n>p->peak) p->peak=n;
    // An unsupported large group must never suppress smaller valid ones.
    if (scaled && n>w->peak) w->peak=n;
    w->pending=NULL;
}
#endif
