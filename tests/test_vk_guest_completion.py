"""Guest-visible completion is independent of backend resource retirement."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
CORE=ROOT/'nxnative/dm/android/gfx_vk_core.c'

class GuestCompletion(unittest.TestCase):
    def test_guest_wait_does_not_wait_for_slot_recycling(self):
        source=CORE.read_text()
        start=source.index('static void guest_completion_publish(')
        publish=source[start:source.index('\n}',start)+2]
        start=source.index('int mtl_wait_guest(uint64_t fence, uint64_t timeout_ns) {')
        waits=source[start:source.index('\nvoid mtl_finish',start)]
        code=r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <time.h>
static pthread_mutex_t g_done_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_done_cv, g_guest_done_cv;
static uint64_t g_done, g_guest_done;
static _Atomic int failure;
static int vk_replay_failure(void) { return atomic_load(&failure); }
static int guest_bytes;
'''+publish+'\n'+waits+r'''
static void *work(void *unused) {
    (void)unused;
    guest_bytes=42;
    guest_completion_publish(1);
    return NULL;
}
int main(void) {
    pthread_condattr_t attr;
    assert(!pthread_condattr_init(&attr));
    assert(!pthread_condattr_setclock(&attr,CLOCK_MONOTONIC));
    assert(!pthread_cond_init(&g_done_cv,&attr));
    assert(!pthread_cond_init(&g_guest_done_cv,&attr));
    pthread_condattr_destroy(&attr);
    assert(!mtl_wait_guest(1,0));
    pthread_t worker;
    assert(!pthread_create(&worker,NULL,work,NULL));
    assert(mtl_wait_guest(1,1000000000));
    assert(guest_bytes==42);
    assert(!mtl_wait(1,0));
    assert(!pthread_join(worker,NULL));
    guest_completion_publish(0);
    assert(mtl_wait_guest(1,0));
    assert(!mtl_wait_guest(2,1000000));
    pthread_mutex_lock(&g_done_mu);
    __atomic_store_n(&g_done,1,__ATOMIC_RELEASE);
    pthread_cond_broadcast(&g_done_cv);
    pthread_mutex_unlock(&g_done_mu);
    assert(mtl_wait(1,0));
    atomic_store(&failure,1);
    assert(mtl_wait_guest(1,0));
    assert(!mtl_wait_guest(2,UINT64_MAX));
    assert(!mtl_wait(2,UINT64_MAX));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c'; p.write_text(code); exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',
                            '-fsanitize=undefined','-fno-sanitize-recover=all',
                            str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_publication_follows_copyback_and_counters_but_precedes_host_retirement(self):
        s=CORE.read_text().split('static void *completion_main(void *a) {',1)[1].split('static void completion_start',1)[0]
        point=s.index('guest_completion_publish(c->fence);')
        self.assertLess(s.index('pools_copy_back('),point)
        self.assertLess(s.index('memcpy((void *)(uintptr_t)o->addr'),point)
        self.assertLess(point,s.index('budget_read_retired('))
        self.assertLess(point,s.index('vkResetCommandBuffer('))
        self.assertLess(point,s.index('__atomic_store_n(&g_done'))
