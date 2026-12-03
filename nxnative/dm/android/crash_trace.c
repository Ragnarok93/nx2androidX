#include "crash_trace.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum { TRACE_CAPACITY = 512 };
static const uint64_t trace_busy = UINT64_C(1) << 63;

typedef struct {
    _Atomic uint64_t published;
    uint64_t event, timestamp_ns, ticket, serial, detail, check;
} trace_record;

typedef struct {
    char magic[8];
    uint64_t capacity, record_bytes, start_ns;
    trace_record records[TRACE_CAPACITY];
} trace_file;

_Static_assert(sizeof(trace_record) == 56, "crash trace record layout");
_Static_assert(sizeof(trace_file) == 32 + TRACE_CAPACITY * 56, "crash trace file layout");
_Static_assert(ATOMIC_LONG_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2,
               "crash trace requires lock-free 64-bit atomics");

static _Atomic(trace_file *) current_trace;
static _Atomic uint64_t next_sequence;
static _Atomic int trace_armed;

static void trace_open(const char *root) {
    static const char *const names[] = {
        "crash_trace.bin", "crash_trace.prev.bin", "crash_trace.prev.2.bin", "crash_trace.prev.3.bin",
    };
    char paths[4][768], temporary[800];
    for (unsigned i = 0; i < 4; i++) {
        int n = snprintf(paths[i], sizeof paths[i], "%s/%s", root, names[i]);
        if (n < 0 || (size_t)n >= sizeof paths[i]) return;
    }
    int n = snprintf(temporary, sizeof temporary, "%s.tmp.XXXXXX", paths[0]);
    if (n < 0 || (size_t)n >= sizeof temporary) return;
    int fd = mkstemp(temporary);
    if (fd < 0) return;

    // Allocate and initialize the complete file before making it available
    // to render threads. The process can continue without a trace on failure.
    trace_file *trace = calloc(1, sizeof *trace);
    if (!trace) goto failed;
    memcpy(trace->magic, "DMTAIL01", sizeof trace->magic);
    trace->capacity = TRACE_CAPACITY;
    trace->record_bytes = sizeof(trace_record);
    struct timespec start;
    if (clock_gettime(CLOCK_MONOTONIC, &start) == 0)
        trace->start_ns = (uint64_t)start.tv_sec * 1000000000u + (uint64_t)start.tv_nsec;
    if (write(fd, trace, sizeof *trace) != (ssize_t)sizeof *trace) goto failed;
    free(trace);
    trace = mmap(NULL, sizeof *trace, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (trace == MAP_FAILED) goto failed;
    for (unsigned i = 0; i < TRACE_CAPACITY; i++)
        atomic_init(&trace->records[i].published, 0);

    for (unsigned i = 3; i > 0; i--) rename(paths[i - 1], paths[i]);
    if (rename(temporary, paths[0]) != 0) {
        munmap(trace, sizeof *trace);
        trace = NULL;
        goto failed;
    }
    close(fd);
    atomic_store_explicit(&current_trace, trace, memory_order_release);
    return;

failed:
    if (trace != MAP_FAILED) free(trace);
    close(fd);
    unlink(temporary);
}

void dm_crash_trace_start(const char *root) {
    static pthread_mutex_t start_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&start_lock);
    if (!atomic_load_explicit(&current_trace, memory_order_acquire))
        trace_open(root);
    pthread_mutex_unlock(&start_lock);
}

int dm_crash_trace_available(void) {
    return atomic_load_explicit(&current_trace, memory_order_acquire) != NULL;
}

void dm_crash_trace_arm(int armed) {
    atomic_store_explicit(&trace_armed, armed != 0, memory_order_relaxed);
}

int dm_crash_trace_armed(void) {
    return atomic_load_explicit(&trace_armed, memory_order_relaxed);
}

void dm_crash_trace_record(enum dm_crash_trace_event event, uint64_t timestamp_ns,
                          uint64_t ticket, uint64_t serial, uint64_t detail) {
    trace_file *trace = atomic_load_explicit(&current_trace, memory_order_acquire);
    if (!trace) return;
    uint64_t sequence = atomic_fetch_add_explicit(&next_sequence, 1, memory_order_relaxed) + 1;
    trace_record *record = &trace->records[(sequence - 1) % TRACE_CAPACITY];
    uint64_t previous = atomic_load_explicit(&record->published, memory_order_acquire);
    if (previous >= sequence ||
        !atomic_compare_exchange_strong_explicit(&record->published, &previous,
            trace_busy | sequence, memory_order_acq_rel, memory_order_relaxed)) return;

    record->event = event;
    record->timestamp_ns = timestamp_ns;
    record->ticket = ticket;
    record->serial = serial;
    record->detail = detail;
    record->check = sequence ^ event ^ timestamp_ns ^ ticket ^ serial ^ detail;
    atomic_store_explicit(&record->published, sequence, memory_order_release);
}
