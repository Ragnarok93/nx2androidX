"""Exercise NVN's actual async queue publication with two producers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AsyncPresentJob(unittest.TestCase):
    def test_queued_present_publishes_exact_job_and_keeps_newer_window_ticket(self):
        source = (ROOT / 'nxnative/dm/gfx/nvn/hle_nvn.c').read_text()
        start = source.index('static uint64_t job_push(')
        end = source.index('\n}', start) + 2
        publish = 'static void job_present_complete('
        retire = '''
static void job_present_complete(const nvn_job *job,uint64_t id,uint64_t ticket) {
    (void)id;
    __atomic_store_n(job->ticket,ticket,__ATOMIC_RELEASE);
}
'''
        if publish in source:
            i = source.index(publish)
            retire = source[i:source.index('\n}', i) + 2]
        harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define ASYNC_FENCE (UINT64_C(1)<<63)
enum {JOB_SUBMIT, JOB_PRESENT};
typedef struct { int kind; uint64_t *ticket, t_enq; } nvn_job;
static nvn_job *g_jobs;
static size_t g_njob,g_capjob,g_job_head;
static _Atomic uint64_t g_job_enq;
static pthread_mutex_t g_job_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_job_cv=PTHREAD_COND_INITIALIZER;
static uint64_t now_ns(void) { return 2; }
static void die(const char *message) { (void)message; abort(); }
void replay_start(void) {}
''' + source[start:end] + retire + r'''
static void *submit(void *arg) {
    (void)arg;
    assert(job_push((nvn_job){.kind=JOB_SUBMIT})==1);
    return NULL;
}
int main(void) {
    pthread_t producer;
    // Baseline guessed the next sequence here, before a competing enqueue.
    uint64_t ticket=ASYNC_FENCE|(atomic_load(&g_job_enq)+1);
    assert(!pthread_create(&producer,NULL,submit,NULL));
    assert(!pthread_join(producer,NULL));
    nvn_job present={.kind=JOB_PRESENT,.ticket=&ticket};
    uint64_t first=job_push(present);
    assert(first==2);
    assert(__atomic_load_n(&ticket,__ATOMIC_ACQUIRE)==(ASYNC_FENCE|first));
    uint64_t second=job_push(present);
    job_present_complete(&present,first,100);
    assert(__atomic_load_n(&ticket,__ATOMIC_ACQUIRE)==(ASYNC_FENCE|second));
    job_present_complete(&present,second,101);
    assert(__atomic_load_n(&ticket,__ATOMIC_ACQUIRE)==101);
    assert(g_njob==3&&g_jobs[1].kind==JOB_PRESENT);
    free(g_jobs);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            case = Path(directory) / 'present_job.c'
            case.write_text(harness)
            executable = case.with_suffix('')
            subprocess.run(['cc', '-D_GNU_SOURCE', '-std=c11', '-Wall', '-Wextra',
                            '-Werror', '-pthread', str(case), '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)
