#ifndef DM_CRASH_TRACE_H
#define DM_CRASH_TRACE_H
#include <stdint.h>

enum dm_crash_trace_event {
    DM_TRACE_SOURCE = 1,
    DM_TRACE_SOURCE_RETIRE,
    DM_TRACE_OUTPUT_SUBMIT,
    DM_TRACE_OUTPUT_COMPLETE,
    DM_TRACE_WSI_RESULT,
    DM_TRACE_DISPLAY,
    DM_TRACE_DQ_WAIT,
    DM_TRACE_REPLAY_SUBMIT,
    DM_TRACE_REPLAY_COMPLETE,
    DM_TRACE_POOL_INIT,
    DM_TRACE_POOL_FINALIZE_BEGIN,
    DM_TRACE_POOL_FINALIZE_END
};

void dm_crash_trace_start(const char *root);
void dm_crash_trace_arm(int armed);
int dm_crash_trace_armed(void);
// Lightweight process-lifetime ring is independent of detailed capture.
int dm_crash_trace_available(void);
void dm_crash_trace_record(enum dm_crash_trace_event event, uint64_t timestamp_ns,
                          uint64_t ticket, uint64_t serial, uint64_t detail);

#endif
