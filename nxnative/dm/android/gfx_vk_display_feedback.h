#pragma once
#include <stdint.h>
#include <string.h>

// Present-owner mapping. Real ticket is zero for generated images and redraws;
// source is zero only for redraws. Keep the ID's own validity across wrap.
enum { DM_DISPLAY_FEEDBACK_SLOTS=64 };
typedef struct {
    uint32_t id;
    int valid;
    uint64_t ticket,source,accepted_ns,desired_ns,actual_ns;
} dm_display_output;
typedef struct {dm_display_output rows[DM_DISPLAY_FEEDBACK_SLOTS];} dm_display_feedback;
static inline void dm_display_clear(dm_display_feedback *f){memset(f,0,sizeof *f);}
static inline void dm_display_map(dm_display_feedback *f,uint32_t id,uint64_t ticket,uint64_t source,
        uint64_t accepted_ns,uint64_t desired_ns){
    f->rows[id%DM_DISPLAY_FEEDBACK_SLOTS]=(dm_display_output){.id=id,.valid=1,
        .ticket=ticket,.source=source,.accepted_ns=accepted_ns,.desired_ns=desired_ns};
}
static inline const dm_display_output *dm_display_record(dm_display_feedback *f,uint32_t id,uint64_t actual_ns){
    dm_display_output *r=&f->rows[id%DM_DISPLAY_FEEDBACK_SLOTS];
    if(!r->valid||r->id!=id||r->actual_ns||!actual_ns)return NULL;
    r->actual_ns=actual_ns;return r;
}
