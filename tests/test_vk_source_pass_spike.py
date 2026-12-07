"""A retired GPU pass spike follows replay source tickets, not guest frame IDs."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class SourcePassSpike(unittest.TestCase):
    def test_spike_source_identity_and_incomplete_timing(self):
        src = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        a = src.index('// DM_VK_PASS_SPIKE=')
        report = src[a:src.index('static int budget_read_retired', a)]
        a = src.index('        int pass_enabled=', src.index('static void *completion_retire_main(void *a) {'))
        queries = src[a:src.index('        // No query pool',a)]
        a = src.index('        if (pass_enabled) {', src.index('vk_replay_work_complete(&g_replay_work,c->source_ticket'))
        completion = queries + src[a:src.index('        pthread_mutex_lock(&g_cmu);', a)]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
 #include <pthread.h>
#include "gfx_vk_replay_spans.h"
enum { PASSQ=512, FPASSQ=512, PT_DISPATCH=99, VK_SUCCESS=0, VK_QUERY_RESULT_64_BIT=1 };
typedef struct { uint32_t w,h,fmt,draws,fidx; } pass_meta;
typedef struct {uint64_t frame,source_ticket,fence; int slot,npass;pass_meta pmeta[PASSQ];} cpend;
static int g_pq=1, fail_query;
static uint64_t duration;
static struct {int dev;unsigned timestamp_bits;struct {struct {double timestampPeriod;} limits;} props;} V={0,64,{{1000000.0}}};
static pthread_mutex_t g_pass_stats_mu=PTHREAD_MUTEX_INITIALIZER;
static double g_pacc[FPASSQ]; static uint32_t g_pcnt[FPASSQ]; static pass_meta g_plast[FPASSQ]; static int g_pmax;
static int pass_times_on(void){return 1;}
static int vkGetQueryPoolResults(int d,int p,uint32_t base,uint32_t n,size_t size,uint64_t *t,int stride,int flags){
    (void)d;(void)p;(void)base;(void)size;(void)stride;(void)flags;
    if(fail_query)return -1;
    for(unsigned i=0;i<n;i+=2){t[i]=100;t[i+1]=100+duration;}return VK_SUCCESS;
}
static double mtl_gpu_ms(uint64_t frame){(void)frame;return 30;}
static double vk_replay_source_ms(uint64_t ticket){return ticket==10?42:ticket==11?-1:40;}
static char logs[16384];
static void log_line(const char *fmt,const char *line){(void)fmt;size_t n=strlen(logs);snprintf(logs+n,sizeof logs-n,"%s\n",line);}
#define VKLOG log_line
''' + report + '\nstatic void retire(const cpend *c){\n' + completion + r'''
}
static void sample(uint64_t ticket,uint64_t frame,int np,int slot,int fail,uint64_t ms,unsigned ordinal){
    cpend c={.source_ticket=ticket,.frame=frame,.slot=slot,.npass=np};
    for(int i=0;i<np;i++)c.pmeta[i]=(pass_meta){1920,1080,1,1,ordinal};
    duration=ms;fail_query=fail;retire(&c);
}
int main(void){
    (void)mtl_gpu_ms;(void)vk_replay_source_ms;
    unsetenv("DM_VK_PASS_SPIKE");
    sample(10,100,1,0,0,15,1);
    sample(10,101,1,0,0,16,2);
    sample(11,101,1,0,0,40,3);
    sample(11,102,1,0,1,2,4);
    sample(11,102,1,-1,0,2,5);
    sample(12,102,1,0,0,1,6);
    // A source with many completed samples must retain the late largest pass.
    for(int i=0;i<5;i++)sample(12,102,512,0,0,1,7);
    sample(12,102,1,0,0,100,8);
    sample(13,102,1,0,0,1,9);
    puts(logs);
    if(!strstr(logs,"GPU_SOURCE_SPIKE source=10 guest_first=100 guest_last=101 replay_ms=42.00 timed_sum_ms=31.00 timed_passes=2 submissions=2 untimed_submits=0 query_limit_submits=0"))return 6;
    assert(strstr(logs,"GPU_SOURCE_SPIKE source=11 guest_first=101 guest_last=102 replay_ms=-1.00 timed_sum_ms=40.00 timed_passes=1 submissions=3 untimed_submits=2 query_limit_submits=0"));
    assert(strstr(logs,"GPU_SOURCE_SPIKE source=12 guest_first=102 guest_last=102 replay_ms=40.00 timed_sum_ms=2661.00 timed_passes=2562 submissions=7 untimed_submits=0 query_limit_submits=5"));
    assert(strstr(logs,"#8 100.00 ms"));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c=Path(tmp)/'case.c';c.write_text(code);exe=c.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(ROOT/'nxnative/dm/android'),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
