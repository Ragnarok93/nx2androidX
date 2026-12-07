#pragma once
#include <pthread.h>
#include <stdint.h>

// Present owner publishes completed GPU spans; replay owner reports in order.
enum { DM_ADPF_GPU_SLOTS=32, DM_ADPF_REPORT_SLOTS=12, DM_ADPF_REPORT_AGE=8 };
typedef struct {uint64_t ticket,epoch;int64_t ns;} dm_adpf_gpu_row;
typedef struct {pthread_mutex_t mu;dm_adpf_gpu_row rows[DM_ADPF_GPU_SLOTS];} dm_adpf_gpu_history;
#define DM_ADPF_GPU_INIT {.mu=PTHREAD_MUTEX_INITIALIZER}
static inline void dm_adpf_gpu_publish(dm_adpf_gpu_history *h,uint64_t t,uint64_t epoch,int64_t ns) {
    if(!t||(epoch&1u)||ns<0)return;
    pthread_mutex_lock(&h->mu);
    dm_adpf_gpu_row *r=&h->rows[t%DM_ADPF_GPU_SLOTS];
    if(r->ticket<t)*r=(dm_adpf_gpu_row){t,epoch,ns};
    pthread_mutex_unlock(&h->mu);
}
static inline int dm_adpf_gpu_read(dm_adpf_gpu_history *h,uint64_t t,uint64_t epoch,int64_t *ns) {
    *ns=0;
    pthread_mutex_lock(&h->mu);
    dm_adpf_gpu_row r=h->rows[t%DM_ADPF_GPU_SLOTS];
    pthread_mutex_unlock(&h->mu);
    if(!t||r.ticket!=t||r.epoch!=epoch)return 0;
    *ns=r.ns;return 1;
}
typedef struct {
    uint64_t ticket,epoch,thread_revision;
    int64_t target,start,wall,cpu,gpu;
    int cpu_complete,gpu_known;
} dm_adpf_report;

// Use the actual immutable source acquisition timestamp, not the gap
// between two adjacent replay presentations (which may drain in bursts).
static inline int64_t dm_adpf_source_wall(int64_t start,int64_t now) {
    return start>0 && now>start ? now-start : 0;
}

// A negative result means no observed participant, not zero work. The
// producer and replay intervals can overlap, including on the same TID.
static inline int64_t dm_adpf_participant_cpu(const int32_t *tids, int count,
        int32_t producer_tid, int64_t producer_ns, int32_t replay_tid,
        int64_t replay_ns, int64_t wall, int *complete) {
    int64_t measured = -1;
    *complete = 0;
    for (int i = 0; i < count; ++i) {
        if (tids[i] == producer_tid && producer_ns >= 0 && producer_ns <= wall) {
            if (producer_ns > measured) measured = producer_ns;
            *complete = count == 1;
        }
        if (tids[i] == replay_tid && replay_ns > measured && replay_ns <= wall)
            measured = replay_ns;
    }
    return measured;
}
typedef struct {uint64_t last;unsigned head,count;dm_adpf_report rows[DM_ADPF_REPORT_SLOTS];} dm_adpf_report_queue;
static inline int dm_adpf_report_push(dm_adpf_report_queue *q,dm_adpf_report r) {
    if(!r.ticket||r.ticket<=q->last||(r.epoch&1u)||r.wall<=0||r.target<=0||q->count==DM_ADPF_REPORT_SLOTS)return 0;
    q->rows[(q->head+q->count)%DM_ADPF_REPORT_SLOTS]=r;++q->count;q->last=r.ticket;return 1;
}
static inline int dm_adpf_report_next(dm_adpf_report_queue *q,dm_adpf_gpu_history *h,uint64_t now,
        uint64_t epoch,int64_t target,uint64_t revision,dm_adpf_report *out) {
    while(q->count){
        dm_adpf_report r=q->rows[q->head];
        // Reject reports from obsolete thread membership before waiting
        // for GPU evidence. They must not block current source reports.
        int current=r.epoch==epoch&&!(epoch&1u)&&r.target==target&&r.thread_revision==revision;
        if(current){
            if(now<r.ticket)return 0;
            r.gpu_known=dm_adpf_gpu_read(h,r.ticket,epoch,&r.gpu);
            if(!r.gpu_known&&now-r.ticket<DM_ADPF_REPORT_AGE)return 0;
        }
        q->head=(q->head+1)%DM_ADPF_REPORT_SLOTS;--q->count;
        if(current){*out=r;return 1;}
    }
    return 0;
}
// AWorkDuration uses zero for an unmeasured component. Keep partial CPU
// evidence for the legacy path and load hints, not the structured report.
static inline int64_t dm_adpf_report_cpu_ns(const dm_adpf_report *r) {
    return r->cpu_complete ? r->cpu : 0;
}
static inline int dm_adpf_report_structured(const dm_adpf_report *r) {
    int64_t cpu = dm_adpf_report_cpu_ns(r);
    return r->gpu_known && r->start > 0 && cpu >= 0 && cpu <= r->wall &&
        r->gpu >= 0 && r->gpu <= r->wall && (cpu || r->gpu);
}
