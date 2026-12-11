"""Replay slot handoff must precede CPU-only aggregates, never GPU proof."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class SlotReady(unittest.TestCase):
    def test_slot_wait_and_pressure(self):
        s=(A/'gfx_vk_core.c').read_text()
        start=s.index('static int slot_wait_ready(')
        body=s[start:s.index('static int slot_recycle(',start)]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include "gfx_vk_bc_pressure.h"
#define VK_REQUIRED_FENCE_WAIT_NS UINT64_C(2000000000)
#define VK_TIMEOUT 2
#define VK_ERROR_UNKNOWN -13
static uint64_t g_done,g_slot_ready;
static unsigned g_slot_waiters;
static pthread_mutex_t g_done_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_slot_ready_cv;
static atomic_int failed;
static int vk_replay_failure(void){return atomic_load(&failed);}
static void replay_fail(const char *where,int result){
    assert(where&&result==VK_TIMEOUT);
    assert(!pthread_mutex_trylock(&g_done_mu));
    atomic_store(&failed,result);pthread_mutex_unlock(&g_done_mu);
}
'''+body+r'''
static void *waiter(void *unused){(void)unused;assert(slot_wait_ready(4));return NULL;}
int main(void){
    pthread_condattr_t attr;assert(!pthread_condattr_init(&attr));
    assert(!pthread_condattr_setclock(&attr,CLOCK_MONOTONIC));
    assert(!pthread_cond_init(&g_slot_ready_cv,&attr));
    assert(!pthread_condattr_destroy(&attr));
    g_done=3;
    pthread_t t;assert(!pthread_create(&t,NULL,waiter,NULL));
    slot_publish_ready(4);assert(!pthread_join(t,NULL));
    assert(g_done==3&&slot_wait_ready(4));
    slot_publish_ready(2);assert(g_slot_ready==4);
    atomic_store(&failed,1);assert(!slot_wait_ready(5));assert(slot_wait_ready(4));
    atomic_store(&failed,0);
    struct timespec before,after;clock_gettime(CLOCK_MONOTONIC,&before);
    assert(!slot_wait_ready(5));clock_gettime(CLOCK_MONOTONIC,&after);
    assert(atomic_load(&failed)==VK_TIMEOUT && g_slot_ready==4 && g_done==3 && !g_slot_waiters);
    assert((after.tv_sec-before.tv_sec)*1000000000ll+after.tv_nsec-before.tv_nsec>=1900000000ll);
    uint64_t mb=1ull<<20;
    assert(!nx_vk_scratch_trim(32*mb,mb,32*mb,8*mb,1,0));
    assert(nx_vk_scratch_trim(32*mb,0,0,8*mb,1,0));
    assert(nx_vk_scratch_trim(8*mb,0,16*mb,8*mb,1,0));
    assert(!nx_vk_scratch_trim(8*mb,0,8*mb,8*mb,1,0));
    assert(!nx_vk_scratch_trim(32*mb,0,0,8*mb,0,0));
    assert(nx_vk_scratch_trim(32*mb,mb,0,8*mb,1,1));
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=8)
