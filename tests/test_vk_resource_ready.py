"""Resource destruction follows slot ownership, not CPU-only aggregates."""
from pathlib import Path
import subprocess
import tempfile
import unittest

A = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'

class ResourceReady(unittest.TestCase):
    def test_fifo_reclaims_before_full_retirement(self):
        src = (A/'gfx_vk_core.c').read_text()
        def extract(signature):
            a = src.index(signature)
            return src[a:src.index('\n}',a)+2]
        helper = extract('static int df_wait_ready(') if 'static int df_wait_ready(' in src else ''
        code = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "gfx_vk_retire_queue.h"
#define VK_ERROR_UNKNOWN -13
static pthread_mutex_t g_done_mu=PTHREAD_MUTEX_INITIALIZER,g_df_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_slot_ready_cv=PTHREAD_COND_INITIALIZER,g_df_cv=PTHREAD_COND_INITIALIZER;
static uint64_t g_slot_ready=3,g_done=2;
static unsigned g_slot_waiters;
static _Atomic int failure;
static vk_retire_queue g_df;
static int destroyed;
static int vk_replay_failure(void){return atomic_load(&failure);}
void replay_fail(const char *s,int result){(void)s;atomic_store(&failure,result);}
uint64_t vk_fence_done(void){return g_done;}
int mtl_wait(uint64_t f,uint64_t ns){(void)f;(void)ns;atomic_store(&failure,1);return 0;}
static void crash_thread_init(void){}
static void df_destroy(vk_retire_entry *d){
    assert(!pthread_mutex_trylock(&g_df_mu));pthread_mutex_unlock(&g_df_mu);
    assert(d->fence==4&&g_done==2&&d->kind==destroyed);
    if(++destroyed==2)atomic_store(&failure,1);
}
''' + extract('static void slot_publish_ready(') + '\n' + helper + '\n' + extract('static void *df_main(') + r'''
int main(void){
    vk_retire_begin(&g_df,4);
    for(int i=0;i<3;i++){
        if(i==2)vk_retire_begin(&g_df,5);
        vk_retire_entry *d=calloc(1,sizeof *d);assert(d);d->kind=i;vk_retire_push(&g_df,d);
    }
    pthread_t t;assert(!pthread_create(&t,NULL,df_main,NULL));
    slot_publish_ready(4);assert(!pthread_join(t,NULL));
    assert(destroyed==2&&g_done==2&&g_slot_ready==4&&!g_slot_waiters);
    assert(g_df.head==g_df.tail&&g_df.head->fence==5);
    free(g_df.head);
    return 0;
}
'''
        self.compile_run(code)

    def test_failed_clock_does_not_enter_timed_wait(self):
        src = (A/'gfx_vk_core.c').read_text()
        def extract(signature):
            a = src.index(signature)
            return src[a:src.index('\n}',a)+2]
        code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <time.h>
static uint64_t g_done=3,g_guest_done=4;
static int g_done_mu,g_done_cv,g_guest_done_cv,clocks,locks,waits;
static unsigned g_done_waiters,g_guest_waiters;
static int vk_replay_failure(void){return 0;}
static int clock_fail(clockid_t id,struct timespec *t){assert(id==CLOCK_MONOTONIC);*t=(struct timespec){0};clocks++;return -1;}
static int lock(int *m){(void)m;locks++;return 0;}
static int unlock(int *m){(void)m;return 0;}
static int wait(int *c,int *m,const struct timespec *t){(void)c;(void)m;(void)t;waits++;return 1;}
#define clock_gettime clock_fail
#define pthread_mutex_lock lock
#define pthread_mutex_unlock unlock
#define pthread_cond_timedwait wait
''' + extract('int mtl_wait_guest(uint64_t fence, uint64_t timeout_ns) {') + '\n' + extract('int mtl_wait(uint64_t fence, uint64_t timeout_ns) {') + r'''
int main(void){
    assert(mtl_wait(3,1000)&&mtl_wait_guest(4,1000));
    assert(!mtl_wait(5,0)&&!mtl_wait_guest(5,0)&&!clocks);
    assert(!mtl_wait(5,1000)&&!mtl_wait_guest(5,1000));
    assert(clocks==2&&!locks&&!waits);
    return 0;
}
'''
        self.compile_run(code)

    def compile_run(self,code):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
