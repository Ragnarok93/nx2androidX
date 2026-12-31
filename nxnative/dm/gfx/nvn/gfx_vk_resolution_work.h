// Estimate transfer cost from prior draws. This hint cannot authorize
// physical ownership or bypass any attachment, format or shader checks.
#ifndef NX_RS_WORK_H
#define NX_RS_WORK_H
#include <stdint.h>
#include <stddef.h>
typedef struct {
    uint64_t key,frame;
    unsigned draws;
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
static inline int nx_rs_work_admit(nx_rs_work *w,uint64_t key,unsigned pct,unsigned loads,int color_only) {
    key^=key>>32;
    key*=UINT64_C(0x9e3779b97f4a7c15);
    // Several passes may start with identical shaders and attachments.
    // Match occurrences in order. A single large pass must not make every
    // one-draw continuation of that pass pay for full-size copies.
    nx_rs_pass_history *p=NULL;
    unsigned prior=0;
    for (unsigned i=0;i<16;i++) {
        nx_rs_pass_history *slot=&w->history[((key>>55)+i)&511];
        if (slot->frame==w->frame) continue;
        if (slot->key==key && slot->frame+1==w->frame) {
            prior=slot->draws;
            p=slot;
            break;
        }
        if (!p || slot->frame<p->frame) p=slot;
    }
    w->pending=p;
    if (p) *p=(nx_rs_pass_history){.key=key,.frame=w->frame};
    // Even a clear-only start pays a full native writeback. With a larger
    // scaled scene present, keep recurring one- or two-draw color composites
    // on their own grid. Resizing a fullscreen copy twice adds bandwidth
    // and can alias text. Do not rule out a game's sole fullscreen pass.
    if (color_only && prior && prior<=2 && w->previous>=8) return 0;
    // Use the largest actually scaled pass as a relative cost reference.
    // Each additional LOAD can incur a full-size import and export. Keep
    // the main scene even in games with very few draws. Unknown groups
    // and untracked occurrences are eligible on their first observation.
    unsigned floor=loads>=3 ? 32 : 8;
    unsigned relative=w->previous/(loads>=3 ? 4 : 16);
    if (relative>floor) floor=relative;
    return pct>=100 || !loads || !prior || prior>=floor || prior>=w->previous;
}
static inline void nx_rs_work_end(nx_rs_work *w,uint64_t draws,int scaled) {
    nx_rs_pass_history *p=w->pending;
    if (!p) return;
    unsigned n=draws>UINT32_MAX?UINT32_MAX:(unsigned)draws;
    p->draws=n;
    // An unsupported large group must never suppress smaller valid ones.
    if (scaled && n>w->peak) w->peak=n;
    w->pending=NULL;
}
#endif
