"""NVN lifetime regression: queued fences cannot signal freed/reused guest syncs."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "nxnative/dm/gfx/nvn"
if not HEADER.is_dir():  # standalone native harness
    HEADER = pathlib.Path(__file__).resolve().parent

SOURCE = r'''
#include "nvn_sync_registry.h"
#include <assert.h>

static nx_sync_registry registry = NX_SYNC_REGISTRY_INIT;
static uint64_t stale;
static void *late_replay(void *unused) {
    (void)unused;
    for (int i = 0; i < 100000; ++i)
        assert(!nx_sync_publish(&registry, stale, 1, 999));
    return NULL;
}
int main(void) {
    uint64_t fence;
    stale = nx_sync_create(&registry);
    assert(stale && !nx_sync_snapshot(&registry, stale, &fence));
    assert(nx_sync_publish(&registry, stale, 1, 42));
    assert(nx_sync_snapshot(&registry, stale, &fence) == 1 && fence == 42);
    nx_sync_destroy(&registry, stale);
    uint64_t replacement = nx_sync_create(&registry);
    assert(replacement && replacement != stale);
    assert(!nx_sync_publish(&registry, stale, 1, 99));
    assert(!nx_sync_snapshot(&registry, replacement, &fence));
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, late_replay, NULL));
    for (uint64_t i = 0; i < 100000; ++i) {
        assert(nx_sync_publish(&registry, replacement, 2, i));
        assert(nx_sync_snapshot(&registry, replacement, &fence) == 2 && fence == i);
    }
    assert(!pthread_join(thread, NULL));
    nx_sync_destroy(&registry, replacement);
    assert(!nx_sync_snapshot(&registry, replacement, &fence));
    assert(!nx_sync_publish(&registry, replacement, 1, 10));
    return 0;
}
'''

class NvnSyncLifetimeTests(unittest.TestCase):
    def test_retired_token_and_concurrent_replay(self):
        with tempfile.TemporaryDirectory() as d:
            src = pathlib.Path(d) / "test.c"
            exe = pathlib.Path(d) / "test"
            src.write_text(SOURCE)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread",
                            "-I", str(HEADER), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_replay_deadline_and_infinite_wait(self):
        path = HEADER / "hle_nvn.c"
        if not path.is_file():
            self.skipTest("production replay source unavailable")
        core = path.read_text()
        start = core.index("static int job_wait(uint64_t id, uint64_t timeout_ns) {")
        implementation = core[start:core.index("\n}\n", start) + 3]
        source = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#define NVN_JOB_WAIT_CLOCK CLOCK_MONOTONIC
static pthread_mutex_t g_job_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_jobdone_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_job_done;
static unsigned timed_calls, waits;
static void die(const char *message) { (void)message; abort(); }
static int test_clock(clockid_t clock, struct timespec *out) {
    assert(clock == CLOCK_MONOTONIC);
    *out = (struct timespec){.tv_sec = 10, .tv_nsec = 900000000};
    return 0;
}
static int test_timedwait(pthread_cond_t *cv, pthread_mutex_t *mu,
                          const struct timespec *deadline) {
    assert(cv == &g_jobdone_cv && mu == &g_job_mu);
    assert(deadline->tv_sec == 131 && deadline->tv_nsec == 100000000);
    return ++timed_calls == 1 ? 0 : ETIMEDOUT;
}
static int test_wait(pthread_cond_t *cv, pthread_mutex_t *mu) {
    assert(cv == &g_jobdone_cv && mu == &g_job_mu);
    ++waits;
    g_job_done = 2;
    return 0;
}
#define clock_gettime test_clock
#define pthread_cond_timedwait test_timedwait
#define pthread_cond_wait test_wait
IMPLEMENTATION

int main(void) {
    assert(job_wait(0, 0) == 0);
    assert(job_wait(1, 0) == -1);
    assert(job_wait(1, 120200000000ull) == -1);
    assert(timed_calls == 2);
    assert(job_wait(2, UINT64_MAX) == 1 && waits == 1);
    assert(job_wait(2, 0) == 0);
}
'''.replace("IMPLEMENTATION", implementation)
        with tempfile.TemporaryDirectory() as d:
            src = pathlib.Path(d) / "wait.c"
            exe = pathlib.Path(d) / "wait"
            src.write_text(source)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread",
                            str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

if __name__ == "__main__":
    unittest.main()
