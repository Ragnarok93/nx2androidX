"""Strict output cadence and bounded transient acquisition retry."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class CommittedPresent(unittest.TestCase):
    def test_retry_and_cadence(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_present_admission.h"
int main(void){
    assert(dm_present_committed_retry(1,1,0));
    assert(dm_present_committed_retry(1,3,150000000));
    assert(dm_present_committed_retry(1,4,4000000));
    assert(dm_present_committed_retry(1,100,100000000));
    assert(!dm_present_committed_retry(1,201,100000000));
    assert(dm_present_committed_wait(50000000,175000000)==25000000);
    assert(dm_present_committed_wait(50000000,200000000)==0);
    assert(dm_present_committed_wait(50000000,0)==50000000);
    assert(dm_present_committed_wait(50000000,UINT64_MAX)==0);
    assert(!dm_present_committed_retry(1,2,200000000));
    assert(!dm_present_committed_retry(0,1,0));
    assert(dm_present_committed_due(1000000000,1001000000,1./60)==1016666667);
    assert(dm_present_committed_due(1000000000,1030000000,1./60)==1030000000);
    assert(dm_present_committed_due(0,1030000000,1./60)==1030000000);
    assert(dm_present_committed_due(UINT64_MAX-1,UINT64_MAX-1,.01)==UINT64_MAX-1);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        s=(A/'gfx_vk_present.c').read_text()
        i=s.index('    // Submit composition immediately.')
        self.assertLess(s.index('if (vkQueueSubmit(V.q, 1, &si, g_pfence[k]))'),i)
        self.assertLess(s.index('vk_native_present_submit(&g_native_consumers,g_pfence[k]',s.index('if (vkQueueSubmit(V.q, 1, &si, g_pfence[k]))')),i)
        self.assertLess(s.index('pthread_mutex_unlock(&g_vk_queue_mu)',i),s.index('clock_nanosleep(',i))
        self.assertLess(s.index('clock_nanosleep(',i),s.index('pthread_mutex_lock(&g_vk_queue_mu)',i))
        self.assertLess(s.index('pthread_mutex_lock(&g_vk_queue_mu)',i),s.index('r = vkQueuePresentKHR',i))

    def test_composition_overlap_preserves_queue_exclusion(self):
        s=(A/'gfx_vk_present.c').read_text()
        i=s.index('    // Submit composition immediately.')
        block=s[i:s.index('    VkPresentInfoKHR pi =',i)]
        code=r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <time.h>
#include "gfx_vk_present_admission.h"
static uint64_t now,g_committed_last_present_ns;
static int g_vk_queue_mu,locked=1,waits,releases,acquires;
static uint64_t mono_ns(void){return now;}
static void unlock(int *m){assert(m==&g_vk_queue_mu&&locked);locked=0;releases++;}
static void lock(int *m){assert(m==&g_vk_queue_mu&&!locked);locked=1;acquires++;}
static int sleep_at(int c,int mode,const struct timespec *at,void *unused){
    (void)c;(void)mode;(void)unused;assert(!locked);waits++;
    if(waits==1)return EINTR;
    now=(uint64_t)at->tv_sec*1000000000ull+at->tv_nsec;
    return 0;
}
#define pthread_mutex_unlock unlock
#define pthread_mutex_lock lock
#define clock_nanosleep sleep_at
static void cadence(int committed,double period){
'''+block+r'''
    assert(locked);
}
int main(void){
    g_committed_last_present_ns=1000000000;now=1001000000;
    cadence(1,1./60);
    assert(now==1016666667&&waits==2&&releases==1&&acquires==1);
    now=1040000000;cadence(1,1./60);
    assert(waits==2&&releases==1&&acquires==1);
    cadence(0,1./60);assert(!g_committed_last_present_ns&&locked);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'overlap.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

