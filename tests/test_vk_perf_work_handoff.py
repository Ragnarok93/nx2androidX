"""An asynchronous present owns its acquisition sample despite producer lookahead."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
class PerfWorkHandoff(unittest.TestCase):
    def test_queued_sample_and_cpu_clock(self):
        android=ROOT/'nxnative/dm/android'
        src=(android/'perf_android.c').read_text()
        block=src[src.index('// hle_nvn.c, the first acquire'):src.index('// The window\'s frame rate:')]
        code=r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#ifdef WORK_HANDOFF
#include "gfx_vk_perf_work.h"
#endif
static int64_t clock_ns=1000000000,reported;
#ifdef WORK_HANDOFF
static int64_t cpu_ns=1000000;
#endif
static uint64_t lifecycle_epoch=2,g_game_period;
static int tid=1;
static unsigned reports;
static int g_hint=1;
static int64_t g_hint_target=16666667;
static uint64_t g_hint_thread_revision;
static struct {int (*update)(int,int64_t);} H;
static int64_t perf_now(void){return clock_ns;}
#ifdef WORK_HANDOFF
static int64_t perf_thread_cpu(void){return cpu_ns;}
#define LOG(...) do { if(0)printf(__VA_ARGS__); }while(0)
#endif
static uint64_t dm_front_lifecycle_epoch(void){return lifecycle_epoch;}
static int dm_lifecycle_source_current(uint64_t a,uint64_t b){return a==b&&!(b&1u);}
static void game_mode_sync(void){}
static void adapt_epoch_reset(void){}
static void hint_init(int64_t p){(void)p;}
static void gpu_turbo(void){}
static int64_t dm_perf_pq_pace(int64_t pq){(void)pq;return 0;}
static void adapt_frame(int64_t w,int64_t t){(void)w;(void)t;}
static void hint_report(int64_t w,int64_t pq,int64_t pace,int64_t t,int64_t target){(void)pq;(void)pace;(void)t;(void)target;reports++;reported=w;}
static void hint_threads_scan(int32_t id){(void)id;}
static int gettid(void){return tid;}
'''+block+r'''
int main(void){
#ifndef WORK_HANDOFF
    fprintf(stderr,"no immutable NVN present work handoff\n");return 1;
#else
    dm_perf_frame_start(0,0);clock_ns+=10000000;cpu_ns+=4000000;
    dm_perf_work_sample first=dm_perf_frame_take();
    assert(first.producer_cpu_known&&first.producer_cpu_ns==4000000);
    dm_perf_frame_start(3000000,1000000);clock_ns+=5000000;cpu_ns+=2000000;
    dm_perf_work_sample second=dm_perf_frame_take();
    assert(second.producer_cpu_known&&second.producer_cpu_ns==2000000);
    assert(first.start+10000000==second.start&&second.pace==3000000);
    dm_perf_frame_start(7000000,0); // next producer acquire precedes first replay
    tid=2;cpu_ns=100;clock_ns+=5000000;
    dm_perf_frame_use(first);dm_perf_frame(1./60.);
    assert(reports==1&&reported==20000000);
    clock_ns+=10000000;dm_perf_frame_use(second);dm_perf_frame(1./60.);
    assert(reports==2&&reported==7000000);
    dm_perf_frame_use((dm_perf_work_sample){0});dm_perf_frame(1./60.);
    assert(reports==2); // missing job sample must not steal future producer acquire
    tid=1;cpu_ns=8000000;dm_perf_work_sample third=dm_perf_frame_take();
    assert(third.start&&third.pace==7000000&&third.producer_cpu_known);
    dm_perf_frame_start(0,0);tid=2;cpu_ns=9000000;
    assert(!dm_perf_frame_take().producer_cpu_known); // different CPU clock
    tid=1;dm_perf_frame_start(0,0);lifecycle_epoch=4;cpu_ns+=1000000;
    assert(!dm_perf_frame_take().producer_cpu_known); // lifecycle crossing
    dm_perf_frame_use(first);dm_perf_frame(1./60.);assert(reports==2);
#endif
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-o',str(exe)]
            if (android/'gfx_vk_perf_work.h').exists():cmd.append('-DWORK_HANDOFF')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
