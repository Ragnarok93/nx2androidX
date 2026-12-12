#pragma once
#include <stdint.h>
#include <string.h>

// Present-owner mapping. Real ticket is zero for generated images and redraws;
// source is zero only for redraws. Keep the ID's own validity across wrap.
// Keep over two seconds of 144 Hz output plus query and scheduling slack.
enum { DM_DISPLAY_FEEDBACK_SLOTS=512, DM_DISPLAY_FEEDBACK_BATCH=320 };
typedef struct {
    uint32_t id;
    int valid;
    uint64_t ticket,source,submitted_ns,accepted_ns,desired_ns,actual_ns;
} dm_display_output;
// Cumulative process-local accounting. Unavailable feedback does not prove a
// dropped frame: only the bounded owner mapping or timing capability was lost.
typedef struct {
    uint64_t accepted, displayed, pending, evicted, reset, untimed;
} dm_display_counts;
typedef struct {
    dm_display_output rows[DM_DISPLAY_FEEDBACK_SLOTS];
    dm_display_counts counts[2]; // real, generated (redraw excluded)
    uint64_t unknown, duplicate, invalid;
} dm_display_feedback;
static inline dm_display_counts *dm_display_kind(dm_display_feedback *f,uint64_t ticket) {
    return &f->counts[ticket ? 0 : 1];
}
static inline void dm_display_clear(dm_display_feedback *f) {
    for (unsigned i=0;i<DM_DISPLAY_FEEDBACK_SLOTS;i++) {
        const dm_display_output *r=&f->rows[i];
        if (r->valid && r->source && !r->actual_ns) {
            dm_display_counts *c=dm_display_kind(f,r->ticket);
            --c->pending; ++c->reset;
        }
    }
    memset(f->rows,0,sizeof f->rows);
}
static inline void dm_display_accept_untimed(dm_display_feedback *f,uint64_t ticket,uint64_t source) {
    if (!source) return;
    dm_display_counts *c=dm_display_kind(f,ticket);
    ++c->accepted; ++c->untimed;
}
static inline void dm_display_map(dm_display_feedback *f,uint32_t id,uint64_t ticket,uint64_t source,
        uint64_t submitted_ns,uint64_t accepted_ns,uint64_t desired_ns){
    dm_display_output *r=&f->rows[id%DM_DISPLAY_FEEDBACK_SLOTS];
    if (r->valid && r->id==id) return; // duplicate mapping cannot earn credit
    if (r->valid && r->source && !r->actual_ns) {
        dm_display_counts *c=dm_display_kind(f,r->ticket);
        --c->pending; ++c->evicted;
    }
    *r=(dm_display_output){.id=id,.valid=1,
        .ticket=ticket,.source=source,.submitted_ns=submitted_ns,
        .accepted_ns=accepted_ns,.desired_ns=desired_ns};
    if (source) {
        dm_display_counts *c=dm_display_kind(f,ticket);
        ++c->accepted; ++c->pending;
    }
}
static inline const dm_display_output *dm_display_record(dm_display_feedback *f,uint32_t id,uint64_t actual_ns){
    dm_display_output *r=&f->rows[id%DM_DISPLAY_FEEDBACK_SLOTS];
    if (!actual_ns) { ++f->invalid; return NULL; }
    if (!r->valid || r->id!=id) { ++f->unknown; return NULL; }
    if (r->actual_ns) { ++f->duplicate; return NULL; }
    // A FIFO image cannot appear before its present request. Use the start
    // of the WSI call, not its return (scanout can occur while it blocks).
    if (actual_ns<r->submitted_ns) { ++f->invalid; return NULL; }
    r->actual_ns=actual_ns;
    if (r->source) {
        dm_display_counts *c=dm_display_kind(f,r->ticket);
        --c->pending; ++c->displayed;
    }
    return r;
}

/* Actual scanout timestamps, not feedback-arrival timestamps. Require a
 * covered half-second window and recent feedback; incomplete/stale history
 * must be explicitly presented as an accepted-rate estimate instead. */
typedef struct { unsigned real,generated; int valid; } dm_display_rate;
static inline dm_display_rate dm_display_rate_sample(const dm_display_feedback *f,uint64_t now) {
    const uint64_t window=UINT64_C(500000000);
    uint64_t oldest=UINT64_MAX,latest=0;
    for(unsigned i=0;i<DM_DISPLAY_FEEDBACK_SLOTS;i++){
        const dm_display_output *r=&f->rows[i];
        if(!r->valid||!r->source||!r->actual_ns||r->actual_ns>now)continue;
        if(r->actual_ns<oldest)oldest=r->actual_ns;
        if(r->actual_ns>latest)latest=r->actual_ns;
    }
    if(latest<window||now-latest>window||oldest>latest-window)return (dm_display_rate){0};
    dm_display_rate rate={.valid=1};
    for(unsigned i=0;i<DM_DISPLAY_FEEDBACK_SLOTS;i++){
        const dm_display_output *r=&f->rows[i];
        if(!r->valid||!r->source||r->actual_ns<=latest-window||r->actual_ns>latest)continue;
        if(r->ticket)rate.real+=2;else rate.generated+=2;
    }
    return rate;
}
