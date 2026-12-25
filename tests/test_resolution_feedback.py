"""Exercise source-ticket matching, timing validity and live 30/40/60 budgets."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'
VK = DM / 'android'
NVN = DM / 'gfx/nvn'


@unittest.skipUnless(shutil.which('cc'), 'host compiler required')
class Feedback(unittest.TestCase):
    def test_source_budget(self):
        perf = (VK/'perf_android.c').read_text()
        readers = perf[perf.index('int64_t dm_perf_rs_producer_cpu_ns('):
                       perf.index('void dm_perf_frame_source(double period,')]
        code = r"""
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_adpf_source.h"
#include "gfx_vk_replay_work.h"
#include "gfx_vk_resolution_live.h"
static dm_adpf_gpu_history g_adpf_gpu=DM_ADPF_GPU_INIT;
static vk_replay_work replay=VK_REPLAY_WORK_INIT;
static struct { int producer_cpu_known; uint64_t epoch; int64_t producer_cpu_ns; } g_bound_frame_work;
static int g_bound_frame_set;
static int dm_lifecycle_source_current(uint64_t a, uint64_t b){return a==b && !(a&1);}
""" + readers + r"""
static unsigned packed,latched=100,request=100,recorded;
static int fps,approve=1,vetoes,fail;
static uint64_t ticket,epoch=2;
unsigned dm_rs_live_config(void) {return packed;}
int dm_rs_target_fps(void) {return fps;}
int nvn_game_fps(void) {return 40;}
int vk_rs_live_available(void) {return 1;}
unsigned vk_rs_live_recorded(void) {return recorded;}
static int vk_quality_recovery_try(unsigned ms){assert(ms==4000);if(!approve)vetoes++;return approve;}
static int vk_rs_set_scale_request(unsigned pct) {
    if(fail)return 0;
    assert(nx_rs_scale_step(pct));
    request=pct;
    return 1;
}
static unsigned vk_replay_source_load_us(uint64_t t,uint32_t *cpu,uint32_t *gpu){
    return vk_replay_work_load_us(&replay,t,cpu,gpu);
}
#define VKLOG(...) ((void)0)
#include "gfx_vk_resolution_feedback.inc"

// Two actual replay submits. The CPU wall clock includes a simulated long
// fence wait. Only the measured active thread times are policy inputs.
static int passes=1,extra,partial,invalid,producer_us=2500;
static void step(unsigned scene_us,unsigned cpu_us) {
    uint64_t t=++ticket;
    assert(vk_replay_work_submit(&replay)==t);
    assert(vk_replay_work_submit(&replay)==t);
    vk_replay_work_complete(&replay,t,scene_us*500ull,!invalid);
    vk_replay_work_complete(&replay,t,scene_us*500ull,!invalid);
    vk_replay_work_close_cpu(&replay,t,1,120000000,1,cpu_us*1000ull,1);
    if(!partial&&!invalid)dm_adpf_gpu_publish(&g_adpf_gpu,t,epoch,(scene_us+extra)*1000ll);
    g_bound_frame_set=1;
    g_bound_frame_work.producer_cpu_known=1;
    g_bound_frame_work.epoch=epoch;
    g_bound_frame_work.producer_cpu_ns=producer_us*1000ll;
    assert(dm_perf_rs_producer_cpu_ns(epoch+2)<0);
    rs_source_feedback(t,epoch,cpu_us*1000ull,dm_perf_rs_producer_cpu_ns(epoch));
    recorded=latched|((latched!=100 && passes)<<NX_RS_PERCENT_BITS);
    rs_source_recorded(t);
    latched=request;
}
static void run(unsigned count,unsigned gpu,unsigned cpu) {
    while(count--)step(gpu,cpu);
}
static void reset(int target) {
    packed=NX_RS_DEFAULT;
    step(10000,3000);
    fps=target;
    packed=nx_rs_live_pack((nx_rs_live_config){NX_RS_ADAPTIVE,75,100});
    step(10000,3000);
    assert(latched==100);
}
int main(void) {
    const int rates[]={30,40,60};
    const unsigned expected[]={100,90,75};
    for(unsigned i=0;i<3;i++) {
        reset(rates[i]);
        // Same synthetic 28 ms native scene, fill cost proportional to pixel area.
        for(unsigned f=0;f<200;f++)step(28000u*latched*latched/10000u,3000);
        assert(latched==expected[i]);
        assert(28000u*latched*latched/10000u<=nx_rs_budget(fps));
        // Near-budget CPU work must not hide GPU misses. Require CPU
        // headroom for recovery even if the GPU has since become idle.
        reset(rates[i]);
        unsigned budget=nx_rs_budget(fps),near=budget*93/100;
        run(30,budget*98/100,near);assert(latched==100);
        run(20,budget+6000,near);assert(latched==95);
        run(90,4000,near);assert(latched==95);
        run(90,budget+6000,budget);assert(latched==95);
        run(90,4000,3000);assert(latched==100);
        // CPU-dominated, GPU-only unknown, then producer-bound intervals.
        reset(rates[i]);
        run(80,50000,35000);assert(latched==100);
        invalid=1; run(50,50000,3000); invalid=0;assert(latched==100);
        producer_us=40000; run(80,50000,3000); producer_us=2500;assert(latched==100);
        // Only full source work (including reconstruction) misses the cap.
        extra=5000;
        run(20,nx_rs_budget(fps)-3500,4000); assert(latched==95);
        extra=0;
        // Incomplete GPU evidence may prove overload, never headroom.
        partial=1;run(130,55000,3000);assert(latched==75);
        run(140,5000,3000);assert(latched==75);
        partial=0;approve=0;int old=vetoes;
        run(70,5000,3000);assert(latched==75&&vetoes>old);
        approve=1;run(360,5000,6000);assert(latched==100);
    }
    // A faster sample every fifth frame must not mask sustained misses.
    reset(60);
    for(int i=0;i<35;i++)step(i%5==0?15000:20000,6000);
    assert(latched==95);
    // New FPS, pause and resume each discard stale samples.
    fps=40; run(15,50000,4000); assert(latched==95);
    ++epoch; run(30,50000,4000); assert(latched==95);
    ++epoch; run(20,50000,4000); assert(latched==95);
    step(50000,4000); assert(latched==90);
    // A request that did not record a physical pass cannot justify another drop.
    passes=0;run(90,50000,4000);assert(latched==90);passes=1;
    reset(0);run(40,20000,3000);assert(latched==100);
    fps=-1;run(100,50000,3000);assert(latched==100);
    // Failed user request retries, fixed and off never adapt.
    packed=nx_rs_live_pack((nx_rs_live_config){NX_RS_FIXED,75,185});
    fail=1;step(50000,3000);assert(latched==100);
    fail=0;run(100,50000,3000);assert(latched==185);
    packed=NX_RS_DEFAULT;step(50000,3000);assert(latched==100);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe=Path(tmp)/'feedback'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',
                            '-I',VK,'-I',NVN,'-x','c','-','-o',exe],input=code,text=True,check=True)
            subprocess.run([exe],check=True)
