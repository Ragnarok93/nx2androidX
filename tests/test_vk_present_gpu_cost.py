"""Source-batch GPU cost includes every submitted output, never redraws."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
class PresentGpuCost(unittest.TestCase):
    def test_batch_retirement_and_measured_residual(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#ifdef PRESENT_GPU_COST
#include "gfx_vk_present_gpu_cost.h"
#include "gfx_vk_source_budget.h"
#include "gfx_vk_recon_headroom.h"
#include "gfx_vk_guest_flow_cost.h"
static double replay(uint64_t t){return t==10?8.:-1.;}
#endif
int main(void){
#ifndef PRESENT_GPU_COST
    fprintf(stderr,"no source-batch presentation GPU timing ledger\n");return 1;
#else
    dm_present_gpu_cost c={0};
    dm_present_gpu_begin(&c,10);
    assert(dm_present_gpu_submit(&c,0)&&dm_present_gpu_submit(&c,1));
    assert(dm_present_gpu_retire(&c,0,400000,1)==10);
    assert(isnan(dm_present_gpu_ms(&c,10))); // not closed
    dm_present_gpu_close(&c,10);
    assert(isnan(dm_present_gpu_ms(&c,10))); // second output still pending
    dm_present_gpu_begin(&c,11);assert(dm_present_gpu_submit(&c,2));
    assert(dm_present_gpu_retire(&c,1,900000,1)==10);
    assert(fabs(dm_present_gpu_ms(&c,10)-1.3)<1e-8);
    assert(!dm_present_gpu_retire(&c,1,900000,1));
    dm_present_gpu_close(&c,11);assert(!dm_present_gpu_submit(&c,3)); // redraw
    dm_present_gpu_retire(&c,2,0,0);assert(isnan(dm_present_gpu_ms(&c,11)));
    dm_present_gpu_begin(&c,12);dm_present_gpu_close(&c,12);
    assert(isnan(dm_present_gpu_ms(&c,12))); // no output submitted
    dm_present_gpu_begin(&c,13);assert(dm_present_gpu_submit(&c,3));dm_present_gpu_close(&c,13);
    dm_present_gpu_clear(&c);assert(!dm_present_gpu_retire(&c,3,1000000,1));
    assert(isnan(dm_present_gpu_ms(&c,13)));
    dm_present_gpu_begin(&c,14);assert(dm_present_gpu_submit(&c,4));dm_present_gpu_close(&c,14);
    dm_present_gpu_begin(&c,14+DM_PRESENT_GPU_ROWS);assert(dm_present_gpu_submit(&c,5));dm_present_gpu_close(&c,14+DM_PRESENT_GPU_ROWS);
    dm_present_gpu_retire(&c,4,9000000,1);dm_present_gpu_retire(&c,5,200000,1);
    assert(isnan(dm_present_gpu_ms(&c,14))&&fabs(dm_present_gpu_ms(&c,14+DM_PRESENT_GPU_ROWS)-.2)<1e-8);
    dm_source_budget b={0};dm_source_budget_begin(&b,10,123,16.666,0,0,1920,1080);
    assert(fabs(dm_source_budget_residual(&b,10,123,8.)-7.666)<1e-8);
    assert(!dm_source_budget_display(&b,9,2.)&&!dm_source_budget_display(&b,10,NAN));
    assert(dm_source_budget_display(&b,10,2.5));assert(!dm_source_budget_display(&b,10,0.));
    assert(fabs(dm_source_budget_residual(&b,10,123,8.)-6.166)<1e-8);
    dm_recon_headroom h={0};dm_recon_cost_key k={{1,2,3}};
    dm_recon_headroom_begin(&h,10,&k,0,0,0,0,0,0,0,0,0);
    assert(dm_recon_headroom_display(&h,10,3.));
    dm_recon_limit lim=dm_recon_headroom_limit(&h,11,&k,16.666,3.333f,replay);
    assert(lim.ticket==10&&fabs(lim.ms-5.666)<.001);
    dm_flow_feedback f=DM_FLOW_FEEDBACK_INIT;dm_flow_feedback_view v={0};
    dm_flow_feedback_publish(&f,10,2,16667,0);
    assert(dm_flow_feedback_external(&f,10,2,4.));
    assert(!dm_flow_feedback_display(&f,10,4,3.));assert(dm_flow_feedback_display(&f,10,2,3.));
    dm_flow_feedback_read(&f,11,2,&v);
    dm_flow_budget p={.valid=1,.generation=1,.backoff=120};p.key.cadence_us=17000;
    dm_guest_flow_costs q={0};dm_guest_flow_cost_record(&q,10,1,3.333f,3.);
    // 16.667 - (8-3) - 4 - 3 = 4.667, affordable.
    assert(dm_guest_flow_cost_observe(&q,&p,&v,11,2,replay)==1&&p.affordable==1);
    dm_flow_feedback f2=DM_FLOW_FEEDBACK_INIT;
    dm_flow_feedback_publish(&f2,10,2,16667,0);dm_flow_feedback_external(&f2,10,2,4.);dm_flow_feedback_display(&f2,10,2,6.);
    dm_flow_feedback_read(&f2,11,2,&v);p.last_sample=0;dm_guest_flow_cost_record(&q,10,1,3.333f,3.);
    // 16.667 - (8-3) - 4 - 6 = 1.667, over budget.
    assert(dm_guest_flow_cost_observe(&q,&p,&v,11,2,replay)==1&&p.slow==1);
#endif
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-lm','-o',str(exe)]
            if (android/'gfx_vk_present_gpu_cost.h').exists():cmd.append('-DPRESENT_GPU_COST')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)

    def test_ready_fence_does_not_repeat_driver_wait(self):
        present=(ROOT/'nxnative/dm/android/gfx_vk_present.c').read_text()
        start=present.index('static void present_cost_collect(void) {')
        body=present[start:present.index('\n}',start)+2]
        code=r'''
#include <assert.h>
#include <stdint.h>
enum {DM_PRESENT_GPU_SLOTS=8,VK_TRUE=1,VK_SUCCESS=0};
static struct {int dev;} V;
static int g_pres_cost_queries=1;
typedef unsigned VkFence;
enum {VK_NATIVE_PRESENT_CONSUMERS=11};
typedef struct {struct {VkFence fence;} slots[VK_NATIVE_PRESENT_CONSUMERS];} native_consumers;
static native_consumers g_native_consumers;
static unsigned g_present_fence_ready=1, polls, retired;
static unsigned g_pfence[8]={1,2,3,4,5,6,7,8};
static struct {uint64_t slot_ticket[8];} g_pres_cost={{1,2,3}};
static int vkWaitForFences(int dev,int count,unsigned *f,int all,uint64_t timeout){
    (void)dev;assert(count==1&&all&&!timeout);polls++;return *f==3?1:0;
}
static void vk_native_present_retire(native_consumers *owner,unsigned f){assert(owner==&g_native_consumers&&f<3);}
static void present_cost_retire(unsigned i){retired++;g_pres_cost.slot_ticket[i]=0;}
'''+body+r'''
int main(void){
    present_cost_collect();assert(polls==2&&retired==2&&g_present_fence_ready==3);
    present_cost_collect();assert(polls==3&&retired==2);
    g_pres_cost_queries=0;present_cost_collect();assert(polls==3);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
