"""Exercise the real pre-submit acquire path with deterministic WSI responses."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class PresentAdmission(unittest.TestCase):
    def test_presentation_fence_reset_and_feedback_do_not_hold_queue_lock(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_present.c').read_text()
        start = source.index('    const unsigned path', source.index('static int present_one('))
        end = source.index('    if (fifo_recovery && r >= 0', start)
        submission = source[start:end]
        lock = submission.index('pthread_mutex_lock(&g_vk_queue_mu)')
        reset = submission.index('vkResetFences(')
        submit = submission.index('vkQueueSubmit(')
        present = submission.index('vkQueuePresentKHR(')
        unlock = submission.index('pthread_mutex_unlock(&g_vk_queue_mu)', present)
        feedback = submission.index('present_time_map(')
        self.assertLess(reset, lock)
        self.assertLess(lock, submit)
        self.assertLess(submit, present)
        self.assertLess(present, unlock)
        self.assertLess(unlock, feedback)

    def test_generated_wait_is_bounded_and_timeout_never_records(self):
        android = ROOT / 'nxnative/dm/android'
        source = (android / 'gfx_vk_present.c').read_text()
        start = source.index('static VkResult present_acquire_slot(')
        end = source.index('    int turned =', start)
        body = source[start:end]
        reset = source.index('g_present_fence_ready &= ~fence_bit;', end)
        reset_call = source.index('vkResetFences(V.dev,1,&g_pfence[k])', end)
        self.assertLess(reset, reset_call)
        modern = 'optional_deadline_ns' in body
        code = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
#ifdef NEW_ADMISSION
#include "gfx_vk_present_admission.h"
#endif
#define VK_TRUE 1
#define VK_NULL_HANDLE 0
#define VK_SUCCESS 0
#define VK_NOT_READY 1
#define VK_TIMEOUT 2
#define VK_SUBOPTIMAL_KHR 1000001003
#define VK_ERROR_OUT_OF_DATE_KHR (-1000001004)
#define VK_ERROR_SURFACE_LOST_KHR (-1000000000)
#define VK_ERROR_DEVICE_LOST (-4)
#define VKLOG(...) ((void)0)
#define VKRED_ONCE(...) ((void)0)
typedef int VkImage, VkResult, vkimg_t, VkFence;
typedef struct {uint32_t width,height;} VkExtent2D;
static struct {int dev,driver_id;} V;
#define VK_DRIVER_ID_MESA_RADV 3
static int radv_opt_in;
static const char *fake_getenv(const char *name){return radv_opt_in && !strcmp(name,"DM_VK_NATIVE_FIFO_RECOVERY") ? "1" : NULL;}
#define getenv fake_getenv
static unsigned g_fg_wsi_relief,loss,lose_on_acquire,lose_on_wait;
static int window_retiring(void){return loss;}
static int g_present_failed,g_swap=1,g_pfence[8],g_acq[8];
static dm_present_acquire_history g_acquire_history;
static unsigned g_pi, g_present_fence_ready;
static VkExtent2D g_sext={1920,1080};
static uint64_t now=1000000000, fence_timeout, fence_delay, acquire_timeout, acquire_delay, retire_delay;
static unsigned timed_slices;
static unsigned acquire_calls, fence_calls, recreates, retired, transient_acquires;
static int g_native_consumers;
static int wait_result, acquire_result, last_rejection;
static unsigned rejected_attempts, fence_rejects;
static int last_fence_rejection;
static uint64_t mono_ns(void){return now;}
#define CLOCK_MONOTONIC 1
#define TIMER_ABSTIME 1
static int fake_sleep(int c,int flags,const struct timespec *at,void *unused){(void)c;(void)flags;(void)unused;uint64_t due=(uint64_t)at->tv_sec*1000000000ull+at->tv_nsec;assert(due>=now);now=due;return 0;}
#define clock_nanosleep fake_sleep
static int vk_pass_dump_user_active(void){return 0;}
static uint64_t vk_refresh_cycle_ns(void){return 8333333;}
static VkExtent2D picture_extent(int w,int h){return (VkExtent2D){(unsigned)w,(unsigned)h};}
static void swap_destroy(void){g_swap=0;}
static int swap_make(void){recreates++;g_swap=1;return 1;}
static int vkWaitForFences(int d,int n,int *f,int all,uint64_t timeout){
    (void)d;(void)n;(void)f;(void)all;fence_calls++;fence_timeout=timeout;now+=fence_delay;if(lose_on_wait)loss=1;return wait_result;
}
#define VK_REQUIRED_FENCE_WAIT_NS UINT64_C(2000000000)
''' + source[source.index('static VkResult present_wait_slot('):source.index('static int g_overlay_upload_slot=-1;')] + r'''
static void present_fence_failure(const char *source,VkResult result){
    assert(source&&result!=VK_SUCCESS);g_present_failed=1;
}
static void spatial_forget_fence(int f){(void)f;}
static void vk_native_present_retire(int *registry, VkFence fence){
    unsigned slot=(g_pi-1)%8;
    assert(registry==&g_native_consumers && fence==g_pfence[slot]);
    assert(g_present_fence_ready&(1u<<slot));++retired;
}
static void present_cost_retire(unsigned slot){assert(slot<8);now+=retire_delay;}
static void overlay_upload_retire(unsigned slot){assert(slot<8&&(g_present_fence_ready&(1u<<slot)));}
static void present_fence_rejected(uint64_t source, int real, uint64_t start, VkResult result) {
    assert(source == 42 && !real && start <= now);
    ++fence_rejects; last_fence_rejection = result;
}
static void present_acquire_rejected(uint64_t source, int real, uint64_t start,
                                     unsigned attempts, VkResult result) {
    (void)real;
    assert(source == 42 && start <= now);
    last_rejection = result;
    rejected_attempts = attempts;
}
static int vkAcquireNextImageKHR(int d,int sw,uint64_t timeout,int s,int f,uint32_t *idx){
    (void)d;(void)sw;(void)s;(void)f;if(lose_on_acquire) loss=1;
    acquire_calls++;acquire_timeout=timeout;now+=acquire_delay;
    if(timed_slices){--timed_slices;now+=timeout;return VK_TIMEOUT;}
    if(transient_acquires){--transient_acquires;return VK_NOT_READY;}
    if(acquire_result==VK_SUCCESS||acquire_result==VK_SUBOPTIMAL_KHR)*idx=0;
    return acquire_result;
}
''' + body + r'''
    (void)im;(void)src;(void)flip_y;(void)period;(void)ticket;(void)with_meta;
    (void)cx;(void)cy;(void)dx;(void)dy;(void)stall_start;(void)stall_fence;(void)stall_acquire;
    return 1; // reached recording; no actual Vulkan calls beyond acquire
}
static int attempt(int generated,uint64_t deadline,const char **why){
    int crop[4]={0,0,1920,1080};
#ifdef NEW_ADMISSION
    return present_one(NULL,1,crop,g_sext,0,1./120.,generated?0:42,!generated,42,deadline,generated?why:NULL,VK_NULL_HANDLE);
#else
    (void)deadline;(void)why;
    return present_one(NULL,1,crop,g_sext,0,1./120.,generated?0:42,!generated);
#endif
}
static void reset_reused_slot(unsigned k){
    unsigned fence_bit=1u<<k;
    ''' + source[reset:source.index('\n', reset)] + r'''
}
int main(void){
    const char *why=NULL;
    uint64_t deadline=now+5000000;
    acquire_result=VK_TIMEOUT;
    if(attempt(1,deadline,&why)){fprintf(stderr,"acquire timeout reached recording\n");return 1;}
    assert(fence_timeout==0 && acquire_timeout==0);
    assert(last_rejection==VK_TIMEOUT && rejected_attempts==1 && retired==1);
    unsigned called=acquire_calls, fences=fence_calls;
    assert(!attempt(1,now,&why)&&acquire_calls==called&&fence_calls==fences&&retired==1);
    assert(!strcmp(why,"generated deadline before fence"));
    g_swap=0;
    assert(!attempt(1,deadline,&why)&&acquire_calls==called&&fence_calls==fences);
    assert(!strcmp(why,"generated no swapchain before fence"));
    g_swap=1;
    fence_delay=5000000;
    assert(!attempt(1,deadline,&why)&&acquire_calls==called&&fence_calls==fences+1);
    assert(!strcmp(why,"generated deadline after fence")&&retired==2);
    fence_delay=0;
    now-=5000000;
    wait_result=VK_TIMEOUT;
    assert(!attempt(1,deadline,&why)&&acquire_calls==called&&retired==2);
    assert(fence_rejects==1&&last_fence_rejection==VK_TIMEOUT);
    wait_result=VK_SUCCESS;acquire_result=VK_NOT_READY;
    assert(!attempt(1,deadline,&why)&&retired==3);
    acquire_result=VK_ERROR_OUT_OF_DATE_KHR;
    assert(!attempt(1,deadline,&why)&&recreates==0);
    assert(last_rejection==VK_ERROR_OUT_OF_DATE_KHR && rejected_attempts==1);
    assert(!attempt(0,0,NULL)&&recreates==1);
    assert(last_rejection==VK_ERROR_OUT_OF_DATE_KHR && rejected_attempts==2);
    acquire_result=VK_SUCCESS;
    assert(attempt(1,deadline,&why));
    acquire_result=VK_SUBOPTIMAL_KHR;
    assert(attempt(1,deadline,&why));
    acquire_result=VK_TIMEOUT;
    assert(!attempt(0,0,NULL)&&acquire_timeout==20000000);
    acquire_result=VK_SUCCESS;
    // Preserve the total required wait, including its final partial slice.
    uint64_t before=now;called=acquire_calls;timed_slices=3;
    assert(!attempt(0,0,NULL)&&acquire_calls==called+3&&rejected_attempts==3);
    assert(now-before==50000000&&acquire_timeout==10000000);
    timed_slices=1;called=acquire_calls;
    assert(attempt(0,0,NULL)&&acquire_calls==called+2);
    lose_on_acquire=1;timed_slices=1;called=acquire_calls;
    assert(!attempt(0,0,NULL)&&acquire_calls==called+1&&loss);
    lose_on_acquire=loss=0;
    assert(attempt(0,0,NULL));
#ifdef NEW_ADMISSION
    assert(dm_present_optional_deadline(now,1./120.,1)>now);
    assert(!dm_present_optional_deadline(now,0,1));
    assert(fabs(dm_present_real_period(1./60.,1./120.,1,0)-1./60.)<1e-8);
    assert(fabs(dm_present_real_period(1./60.,1./120.,1,1)-1./120.)<1e-8);
    assert(fabs(dm_present_real_period(1./30.,1./120.,3,1)-.025)<1e-8);
#endif
    uint64_t generation_deadline=now+8000000;
    assert(dm_present_generation_fits(now,generation_deadline,7.0));
    assert(!dm_present_generation_fits(now,generation_deadline,8.0));
    assert(!dm_present_generation_fits(generation_deadline,generation_deadline,0));
    assert(dm_present_generation_fits(now,generation_deadline,NAN));
    assert(dm_present_generation_fits(now,0,55.0)); // no deadline available
    for (unsigned planned=1; planned<=3; ++planned) {
        for (unsigned accepted=0; accepted<=planned; ++accepted) {
            double hold=1./120., period=hold*(planned+1);
            double healthy=dm_present_recovery_period(period,hold,planned,accepted,now,generation_deadline);
            assert(fabs(healthy-hold*(planned+1-accepted))<1e-8);
            double late=dm_present_recovery_period(period,hold,planned,accepted,generation_deadline,generation_deadline);
            assert(fabs(late-hold)<1e-8);
        }
    }
    assert(dm_present_recovery_period(1./60.,0,0,0,now,now)==1./60.);
    // All drivers acquire optional images nonblocking. The RADV opt-in
    // still owns its contention cooldown, not the common acquisition policy.
    V.driver_id=VK_DRIVER_ID_MESA_RADV; radv_opt_in=1;
    acquire_result=VK_NOT_READY; deadline=now+5000000;
    assert(!attempt(1,deadline,&why) && acquire_timeout==0);
    acquire_delay=62000000; acquire_result=VK_SUCCESS;
    assert(attempt(1,deadline,&why) && acquire_timeout==0); // acquired image must be consumed
    acquire_delay=0; called=acquire_calls; fences=fence_calls;
    assert(!attempt(1,now+5000000,&why) && acquire_calls==called && fence_calls==fences);
    assert(!strcmp(why,"generated RADV acquire cooldown"));
    assert(attempt(0,0,NULL) && acquire_timeout==20000000);
    now+=150000000;
    assert(attempt(1,now+5000000,&why) && acquire_timeout==0);
    acquire_delay=30000000;
    assert(attempt(0,0,NULL)); acquire_delay=0; called=acquire_calls;
    assert(!attempt(1,now+5000000,&why) && acquire_calls==called);
    V.driver_id=0;
    assert(attempt(1,now+5000000,&why) && acquire_timeout==0);
    V.driver_id=VK_DRIVER_ID_MESA_RADV; radv_opt_in=0;
    assert(attempt(1,now+5000000,&why) && acquire_timeout==0);
    // A prior successful poll covers this slot only up to the next reset.
    g_pi=0; g_present_fence_ready=1u; wait_result=VK_TIMEOUT;
    fences=fence_calls;
    assert(attempt(1,now+5000000,&why) && fence_calls==fences);
    reset_reused_slot(0);
    g_pi=0; called=acquire_calls;
    assert(!attempt(1,now+5000000,&why));
    assert(fence_calls==fences+1 && acquire_calls==called);
    // Fence retirement was quick but CPU-side query/consumer retirement
    // consumed the remaining deadline. Never reach WSI with stale slack.
    g_present_fence_ready=0;wait_result=VK_SUCCESS;acquire_result=VK_SUCCESS;
    retire_delay=6000000; called=acquire_calls;
    assert(!attempt(1,now+5000000,&why) && acquire_calls==called);
    assert(!strcmp(why,"generated deadline after fence"));
    retire_delay=0;
    assert(attempt(0,0,NULL) && acquire_timeout==20000000);
    // Committed images ignore the legacy optional cooldown and wait on
    // the same slot until transient acquisition pressure clears.
    acquire_result=VK_SUCCESS;transient_acquires=6;called=acquire_calls;
    uint64_t begin=now;
    assert(attempt(1,DM_PRESENT_COMMITTED_BATCH,&why)&&acquire_calls==called+7&&acquire_timeout==20000000);
    assert(now-begin==6000000);
    lose_on_acquire=1;transient_acquires=1;called=acquire_calls;
    assert(!attempt(1,DM_PRESENT_COMMITTED_BATCH,&why)&&acquire_calls==called+1);
    assert(!attempt(0,0,NULL)&&acquire_calls==called+1);
    loss=0;
    assert(attempt(0,0,NULL)&&loss); // already acquired, must consume
    loss=lose_on_acquire=0;
    acquire_result=VK_TIMEOUT;called=acquire_calls;begin=now;
    assert(!attempt(1,DM_PRESENT_COMMITTED_BATCH,&why)&&!g_present_failed&&acquire_calls==called+200);
    assert(now-begin==DM_PRESENT_COMMITTED_BUDGET);
    assert(g_fg_wsi_relief==2);
    assert(!strcmp(why,"committed acquire safety timeout"));
    acquire_result=VK_SUCCESS;called=acquire_calls;
    assert(attempt(0,DM_PRESENT_COMMITTED_BATCH,NULL)&&acquire_calls==called+1);
    acquire_result=VK_NOT_READY;called=acquire_calls;begin=now;
    assert(!attempt(0,DM_PRESENT_COMMITTED_BATCH,NULL)&&!g_present_failed&&acquire_calls==called+200);
    assert(now-begin==DM_PRESENT_COMMITTED_BUDGET);
    acquire_result=VK_SUCCESS;called=acquire_calls;
    assert(attempt(1,DM_PRESENT_COMMITTED_BATCH,&why)&&acquire_calls==called+1);
    wait_result=VK_TIMEOUT;lose_on_wait=1;called=acquire_calls;fences=fence_calls;
    g_present_fence_ready=0;
    assert(!attempt(0,0,NULL)&&!g_present_failed&&fence_calls==fences+1);
    assert(!g_present_fence_ready&&acquire_calls==called&&fence_timeout==20000000);
    lose_on_wait=loss=0;fences=fence_calls;fence_delay=20000000;
    assert(present_wait_slot(1,VK_REQUIRED_FENCE_WAIT_NS)==VK_TIMEOUT&&fence_calls==fences+100);
    wait_result=VK_SUCCESS;fence_delay=0;
    acquire_result=VK_ERROR_DEVICE_LOST;called=acquire_calls;
    assert(!attempt(1,now+5000000,&why)&&g_present_failed&&acquire_calls==called+1);
    assert(!attempt(0,0,NULL)&&acquire_calls==called+1);
    puts("finite WSI timeout, predictive admission, chronological real interval and device loss: PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 'present.c'
            c.write_text(code)
            exe = c.with_suffix('')
            cmd = ['cc','-std=c11','-Wall','-Wextra','-Wno-unused-function','-Wno-unused-parameter',
                   '-I', str(android), str(c), '-lm', '-o', str(exe)]
            if modern:
                cmd.append('-DNEW_ADMISSION')
            subprocess.run(cmd, check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
