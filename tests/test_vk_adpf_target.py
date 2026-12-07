"""A hint uses the confirmed current target, retrying rejected target updates."""
import subprocess,tempfile,unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
class AdpfTarget(unittest.TestCase):
    def test_target_update_precedes_report_and_requires_ack(self):
        android=ROOT/'nxnative/dm/android'
        src=(android/'perf_android.c').read_text()
        block=src[src.index('static int64_t g_prev_present;'):src.index('// The window\'s frame rate:')]
        code=r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include "gfx_vk_perf_work.h"
#define LOG(...) do {if(0)printf(__VA_ARGS__);}while(0)
static int64_t now=1000000000,reported_target;
static uint64_t g_game_period;
static unsigned updates,reports;
static int reject;
static int g_hint=1;
static int64_t g_hint_target=16666667;
static uint64_t g_hint_thread_revision=7;
static int update(int hint,int64_t p){assert(hint&&(p==33333333||p==16666666));updates++;return reject;}
static struct {int (*update)(int,int64_t);} H={update};
static int64_t perf_now(void){return now;}
static int64_t perf_thread_cpu(void){return -1;}
static uint64_t dm_front_lifecycle_epoch(void){return 2;}
static int dm_lifecycle_source_current(uint64_t a,uint64_t b){return a==b&&!(b&1u);}
static void game_mode_sync(void){}
static void adapt_epoch_reset(void){}
static void hint_init(int64_t p){(void)p;}
static void gpu_turbo(void){}
static int64_t dm_perf_pq_pace(int64_t pq){(void)pq;return 0;}
static void adapt_frame(int64_t w,int64_t t){(void)w;(void)t;}
static void hint_report(int64_t w,int64_t pq,int64_t pace,int64_t t,int64_t target){(void)w;(void)pq;(void)pace;(void)t;reported_target=target;reports++;}
static void hint_threads_scan(int32_t id){(void)id;}
static int gettid(void){return 1;}
'''+block+r'''
static void frame(void){dm_perf_frame_start(0,0);now+=10000000;dm_perf_frame(1./30.);}
int main(void){
    reject=1;frame();
    assert(updates==1&&reports==1&&reported_target==16666667&&g_hint_thread_revision==7);
    if(g_hint_target!=16666667){fprintf(stderr,"rejected target recorded as accepted\n");return 1;}
    reject=0;frame(); // no Binder retry every frame
    assert(updates==1&&reports==2&&reported_target==16666667);
    now+=500000000;frame();
    assert(updates==2&&reports==3&&reported_target==33333333&&g_hint_target==33333333&&g_hint_thread_revision==8);
    frame();assert(updates==2&&reports==4&&reported_target==33333333&&g_hint_thread_revision==8);
    dm_perf_frame_start(0,0);now+=10000000;dm_perf_frame(1./60.);
    assert(updates==3&&reports==5&&reported_target==16666666&&g_hint_thread_revision==9);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-o',str(exe)],check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
