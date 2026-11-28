#pragma once
#include <stdint.h>

// Acquisition metadata travels with an actual NVN present job. CPU clock
// samples are valid only on the producer thread and within one lifecycle.
typedef struct {
    int64_t start,pace,pq;
    uint64_t epoch;
    int64_t producer_cpu_start_ns,producer_cpu_ns;
    int32_t producer_tid;
    int producer_cpu_known;
} dm_perf_work_sample;
dm_perf_work_sample dm_perf_frame_take(void);
void dm_perf_frame_use(dm_perf_work_sample work);
