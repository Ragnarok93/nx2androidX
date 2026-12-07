"""Adaptive pacing uses exact percentiles and lifecycle-local workload evidence."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class AdaptiveRank(unittest.TestCase):
    def run_case(self, code):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
    def test_exact_rank_and_descending_window(self):
        src=(A/'perf_android.c').read_text()
        a=src.index('static int64_t work_pct(')
        fn=src[a:src.index('\n}',a)+2].replace('while (i<=gt) {','while (i<=gt) { ++probes;')
        self.run_case(r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
static int64_t g_work_hist[64]; static int g_nwork; static unsigned probes;
'''+fn+r'''
static int cmp(const void *a,const void *b){int64_t x=*(const int64_t*)a,y=*(const int64_t*)b;return (x>y)-(x<y);}
int main(void){
 g_nwork=64;for(int i=0;i<64;i++)g_work_hist[i]=64-i;
 assert(work_pct(90)==58);printf("descending rank probes: %u\n",probes);
 assert(probes>0&&probes<512);
 uint32_t seed=23;unsigned checks=0;
 for(int trial=0;trial<2000;trial++){
  seed=seed*1664525u+1013904223u;g_nwork=seed%128;int n=g_nwork<64?g_nwork:64;int64_t sorted[64];
  for(int i=0;i<n;i++){seed=seed*1664525u+1013904223u;g_work_hist[i]=trial%3==0?seed%8:trial%3==1?INT64_MIN+(int64_t)seed:INT64_MAX-(int64_t)seed;sorted[i]=g_work_hist[i];}
  qsort(sorted,n,sizeof *sorted,cmp);
  for(int q=1;q<100;q++){assert(work_pct(q)==(n<16?0:sorted[n*q/100]));checks++;}
 }
 printf("%u exact rank checks PASS\n",checks);
}
''')
    def test_lifecycle_resets_evidence_not_selected_step(self):
        src=(A/'perf_android.c').read_text()
        a=src.index('static inline void adapt_epoch_reset(')
        fn=src[a:src.index('\n}',a)+2]
        a=src.index('    if (g_prev_epoch != epoch)',src.index('void dm_perf_frame(double'))
        transition=src[a:src.index('    game_mode_sync();',a)]
        self.run_case(r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static int g_step=1,g_nwork=64,g_nshown=64,g_ok_frames=121;
static int64_t g_last_change=10,g_last_up=20,g_up_hold=60000000000ll;
typedef struct { uint64_t count; int64_t start; int step, guest_controls; } dm_rate_conflict;
static dm_rate_conflict g_rate_conflict={55,10,1,1};
'''+fn+r'''
static int64_t g_prev_present=100;static uint64_t g_prev_epoch=2;
static void transition(uint64_t epoch){
'''+transition+r'''
    g_prev_epoch=epoch;
}
int main(void){
 transition(2);assert(g_nwork==64&&g_nshown==64&&g_ok_frames==121);
 transition(3);assert(!g_nwork&&!g_nshown&&!g_ok_frames&&!g_last_change&&!g_last_up&&g_up_hold==2000000000ll&&!g_prev_present);
 assert(g_step==1&&g_rate_conflict.guest_controls&&!g_rate_conflict.start);
 g_nwork=1;transition(3);assert(g_nwork==1);transition(4);assert(!g_nwork&&g_step==1);
 puts("hold/resume resets stale evidence; selected step and guest ownership preserved PASS");
}
''')
