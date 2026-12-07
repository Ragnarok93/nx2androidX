#pragma once
#include <stdint.h>
#include <stdlib.h>

enum { DM_ADPF_MAX_THREADS=6 };
enum { DM_ADPF_WORKER_REPLAY, DM_ADPF_WORKER_PRESENT, DM_ADPF_WORKER_COMPLETE, DM_ADPF_WORKER_RETIRE, DM_ADPF_WORKER_COUNT };
void dm_perf_critical_thread(unsigned role, int active);

// Critical workers can be almost idle in CPU sampling while still owning
// the next frame's completion. Keep their TIDs ahead of sampled workers.
static inline int dm_adpf_push_tid(int32_t pick[DM_ADPF_MAX_THREADS], int n, int32_t tid) {
    if (tid <= 0 || n >= DM_ADPF_MAX_THREADS) return n;
    for (int i=0; i<n; ++i) if (pick[i]==tid) return n;
    pick[n++]=tid;
    return n;
}
static inline int dm_adpf_merge_tasks(int32_t self, int32_t producer,
        const int32_t *critical, int nc, const int32_t *sampled, int ns,
        int32_t pick[DM_ADPF_MAX_THREADS]) {
    int n=dm_adpf_push_tid(pick,0,self);
    n=dm_adpf_push_tid(pick,n,producer);
    for (int i=0; i<nc; ++i) n=dm_adpf_push_tid(pick,n,critical[i]);
    for (int i=0; i<ns; ++i) n=dm_adpf_push_tid(pick,n,sampled[i]);
    return n;
}

typedef struct { int32_t tid; uint64_t ticks; } dm_adpf_task;
static inline int dm_adpf_task_compare(const void *a, const void *b) {
    int32_t x = ((const dm_adpf_task *)a)->tid, y = ((const dm_adpf_task *)b)->tid;
    return (x > y) - (x < y);
}
// Match each sampled TID once; unknown, reset and newly created counters
// do not become fabricated work. Keep at most five workers plus the owner.
static inline int dm_adpf_pick_tasks(dm_adpf_task *prev, int np,
        dm_adpf_task *cur, int nc, int32_t self, double need, int32_t pick[6]) {
    pick[0] = self;
    if (np <= 0 || nc <= 0) return 1;
    if (np > 1) qsort(prev, (size_t)np, sizeof *prev, dm_adpf_task_compare);
    if (nc > 1) qsort(cur, (size_t)nc, sizeof *cur, dm_adpf_task_compare);
    uint64_t top[5] = {0};
    int n = 0, j = 0;
    for (int i = 0; i < nc && j < np; ++i) {
        while (j < np && prev[j].tid < cur[i].tid) ++j;
        if (j == np) break;
        if (prev[j].tid != cur[i].tid || cur[i].tid == self || cur[i].ticks <= prev[j].ticks) continue;
        uint64_t used = cur[i].ticks - prev[j].ticks;
        if (used < need) continue;
        int k = 0;
        while (k < n && top[k] >= used) ++k;
        if (k == 5) continue;
        if (n < 5) ++n;
        for (int l = n - 1; l > k; --l) { top[l] = top[l - 1]; pick[l + 1] = pick[l]; }
        top[k] = used; pick[k + 1] = cur[i].tid;
    }
    return n + 1;
}
