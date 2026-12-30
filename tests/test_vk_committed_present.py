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
    assert(dm_present_committed_due(1000000000,1017066667,1./60)==1016666667);
    assert(dm_present_committed_due(1000000000,1017666668,1./60)==1017666668);
    assert(dm_present_committed_due(0,1030000000,1./60)==1030000000);
    assert(dm_present_committed_due(UINT64_MAX-1,UINT64_MAX-1,.01)==UINT64_MAX-1);
    // Fixed wake-up jitter must not grow linearly into lost output FPS.
    const uint64_t start=1000000000,step=16666667,jitter=400000;
    uint64_t anchor=start,actual=start;
    for(unsigned i=1;i<=600;i++){
        uint64_t due=dm_present_committed_due(anchor,actual,1./60);
        assert(due>=actual && due-actual>=step-1000000);
        actual=due+jitter;
        anchor=dm_present_committed_anchor(due,actual,1./60);
    }
    assert(actual-start<=600*step+jitter);
    assert(dm_present_committed_anchor(1000000000,1030000000,1./60)==1030000000);
    assert(dm_present_committed_anchor(1000000000,1001000001,1./60)==1001000001);
    assert(dm_present_committed_anchor(1000000000,999999999,1./60)==999999999);
    assert(dm_present_committed_anchor(0,1000000000,1./60)==1000000000);
    assert(dm_present_committed_anchor(1000000000,1000400000,NAN)==1000400000);
    assert(dm_present_committed_anchor(1000000000,1000400000,1./1000)==1000400000);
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
static uint64_t now,g_committed_last_present_ns,optional_deadline_ns;
static int flexible,g_pace_source_recovery;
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
static void cadence(int committed,int recovering,double period){
'''+block+r'''
    assert(locked);
    if(committed || flexible)assert(committed_due==now);
    else assert(!committed_due);
}
int main(void){
    g_committed_last_present_ns=1000000000;now=1001000000;
    cadence(1,0,1./60);
    assert(now==1016666667&&waits==2&&releases==1&&acquires==1);
    now=1040000000;cadence(1,0,1./60);
    assert(waits==2&&releases==1&&acquires==1);
    // An overdue real-only source retains the lock but never sleeps.
    g_committed_last_present_ns=1050000000;now=1051000000;
    cadence(1,1,1./30);
    assert(now==1051000000&&waits==2&&releases==1&&acquires==1&&locked);
    cadence(0,0,1./60);assert(!g_committed_last_present_ns&&locked);
    // A 40 FPS source retains a 25 ms interval without snapping to 60 Hz.
    flexible=1;g_committed_last_present_ns=now;
    uint64_t start=now;
    cadence(0,0,1./40);assert(now==start+25000000 && releases==2 && acquires==2);
    g_committed_last_present_ns=now;g_pace_source_recovery=1;
    cadence(0,0,1./40);assert(now==start+25000000 && releases==2);
    g_pace_source_recovery=0;optional_deadline_ns=now;
    cadence(0,0,1./40);assert(now==start+25000000 && releases==2);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'overlap.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

