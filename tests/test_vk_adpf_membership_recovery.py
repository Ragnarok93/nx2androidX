"""ADPF producer identity and failed membership updates retain only live evidence."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class AdpfMembershipRecovery(unittest.TestCase):
    def test_producer_lifecycle_retry_and_sampled_pruning(self):
        src=(A/'perf_android.c').read_text()
        def extract(sig):
            a=src.index(sig)
            return src[a:src.index('\n}',a)+2]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "gfx_vk_perf_work.h"
static int32_t g_hint_producer;
static uint64_t g_hint_producer_epoch;
static int64_t now=1000000000;
static unsigned probes;
static int32_t live=17;
static int prune;
static int64_t perf_now(void){return now;}
static int task_ticks(int32_t tid,uint64_t *ticks){++probes;*ticks=0;return prune?tid!=19&&tid!=21:tid==live;}
static int dm_lifecycle_source_current(uint64_t a,uint64_t b){return a==b&&!(b&1u);}
'''+extract('static void hint_producer_update(')+'\n'+extract('static void hint_prune_sampled(')+r'''
int main(int argc,char **argv){
    dm_perf_work_sample w={.start=1,.epoch=2,.producer_tid=17};
    hint_producer_update(&w,2);assert(g_hint_producer==17&&probes==1);
    for(int i=0;i<100;i++)hint_producer_update(&w,2);
    assert(probes==1);
    if(argc>1&&argv[1][0]=='s'){
        w.start=0;hint_producer_update(&w,2);assert(!g_hint_producer);
        w.start=1;hint_producer_update(&w,2);assert(g_hint_producer==17);
        w.epoch=4;hint_producer_update(&w,2);assert(!g_hint_producer);
        return 0;
    }
    w.producer_tid=99;hint_producer_update(&w,2);assert(!g_hint_producer&&probes==2);
    for(int i=0;i<100;i++){now+=1000000;hint_producer_update(&w,2);}
    printf("failed producer lookups: %u\n",probes-1);assert(probes==2);
    now+=400000000;live=99;hint_producer_update(&w,2);assert(g_hint_producer==99&&probes==3);
    w.epoch=4;hint_producer_update(&w,4);assert(g_hint_producer==99&&probes==4);
    hint_producer_update(&w,5);assert(!g_hint_producer&&probes==4);
    prune=1;probes=0;
    int32_t sampled[]={17,19,21,22,0,23},critical[]={17,21};
    hint_prune_sampled(sampled,6,critical,2);
    assert(sampled[0]==17&&sampled[1]==0&&sampled[2]==21&&sampled[3]==22&&sampled[4]==0&&sampled[5]==23);
    assert(probes==3);
    puts("producer lifecycle, bounded retry and sampled pruning PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            for args in ([],['stale']):
                subprocess.run([str(exe),*args],check=True,timeout=5)
        scan=extract('static void hint_threads_scan(')
        self.assertIn('if (H.set_threads(g_hint, pick, (size_t)npick)) {\n        hint_prune_sampled',scan)
        self.assertIn('hint_producer_update(g_bound_frame_set?&g_bound_frame_work:NULL,g_adpf_epoch);',extract('void dm_perf_frame_source('))
