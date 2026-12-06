"""Exercise production NVN FIFO growth, wrap, fence publication and fast waits."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class ReplayFIFO(unittest.TestCase):
    def test_wrapped_growth_and_constant_cost_retirement(self):
        source = (ROOT / "nxnative/dm/gfx/nvn/hle_nvn.c").read_text()
        def extract(signature):
            start = source.index(signature)
            return source[start:source.index("\n}", start) + 2]
        code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define ASYNC_FENCE (UINT64_C(1)<<63)
#define NVN_JOB_WAIT_CLOCK CLOCK_REALTIME
#define JOB_RING 4096
enum {JOB_SUBMIT, JOB_PRESENT};
typedef struct {int kind; uint64_t *ticket,t_enq,payload;} nvn_job;
static nvn_job *g_jobs;
static size_t g_njob,g_capjob,g_job_head;
static _Atomic uint64_t g_job_enq;
static uint64_t g_job_done,g_job_fence[JOB_RING];
static pthread_mutex_t g_job_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_job_cv=PTHREAD_COND_INITIALIZER,g_jobdone_cv=PTHREAD_COND_INITIALIZER;
static unsigned locks, moves;
static uint64_t fence;
static int lock(pthread_mutex_t *mu){++locks;return pthread_mutex_lock(mu);}
static void *move(void *dst,const void *src,size_t n){++moves;return memmove(dst,src,n);}
#define pthread_mutex_lock lock
#define memmove move
static uint64_t mtl_last_fence(void){return fence;}
static uint64_t now_ns(void){return 2;}
static void die(const char *message){(void)message;abort();}
void replay_start(void){}
''' + '\n'.join(extract(s) for s in (
            'static void replay_complete_job(void) {',
            'static uint64_t job_push(',
            'static int job_wait(uint64_t id, uint64_t timeout_ns) {')) + r'''
static void enqueue(uint64_t id){assert(job_push((nvn_job){.payload=id})==id);}
static void retire(uint64_t id){
    assert(g_njob && g_jobs[g_job_head].payload==id);
    fence=id*3;replay_complete_job();
    assert(__atomic_load_n(&g_job_done,__ATOMIC_ACQUIRE)==id);
    assert(g_job_fence[id%JOB_RING]==fence);
}
int main(void){
    (void)move;
    for(uint64_t i=1;i<=64;i++)enqueue(i);
    for(uint64_t i=1;i<=40;i++)retire(i);
    for(uint64_t i=65;i<=160;i++)enqueue(i); // wrap then grow with live entries
    assert(g_njob==120 && g_capjob==128);
    for(uint64_t i=41;i<=160;i++)retire(i);
    assert(!g_njob);
    for(uint64_t i=161;i<=10000;i++){enqueue(i);retire(i);}
    assert(!moves); // no queue shifts at retirement
    unsigned before=locks;
    for(int i=0;i<10000;i++)assert(job_wait(10000,UINT64_MAX)==0);
    assert(job_wait(10001,0)==-1 && locks==before);
    assert(job_wait(10001,1000)==-1 && locks==before+1);
    free(g_jobs);puts("FIFO wrap/growth, fence order, 10000 fast waits PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "fifo.c"
            src.write_text(code)
            exe = src.with_suffix("")
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread",
                            "-fsanitize=undefined", "-fno-sanitize-recover=all",
                            str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
