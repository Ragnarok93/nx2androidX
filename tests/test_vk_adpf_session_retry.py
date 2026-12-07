"""Transient ADPF refusal is recoverable without repeated library loads or per-frame Binder calls."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
class AdpfSessionRetry(unittest.TestCase):
    def test_retry_and_disabled_paths(self):
        source=(ROOT/'nxnative/dm/android/perf_android.c').read_text()
        a=source.index('static void hint_init(')
        body=source[a:source.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#define RTLD_NOW 2
#define DM_ADPF_MAX_THREADS 6
#define LOG(...) do {if(0)printf(__VA_ARGS__);}while(0)
typedef int APerformanceHintManager;
typedef int APerformanceHintSession;
static int session,manager,wd;
static APerformanceHintSession *g_hint;
static int64_t g_hint_target,now=1000000000;
static int32_t g_hint_tids[8]; static int g_hint_n;
static void *g_wd;
static unsigned turbo,loads,lookups,gets,creates,wd_creates;
static int manager_ready,session_ready,disabled,missing;
static int64_t perf_now(void){return now;}
static int gettid(void){return 42;}
static int hint_critical_pick(int32_t self,int32_t pick[DM_ADPF_MAX_THREADS]) { pick[0]=self; return 1; }
static void gpu_turbo(void){turbo++;}
static char *mock_getenv(const char *s){assert(!strcmp(s,"DM_NO_ADPF"));return disabled?"1":NULL;}
#define getenv mock_getenv
static void *dlopen(const char *s,int flags){assert(!strcmp(s,"libandroid.so")&&flags==RTLD_NOW);loads++;return &manager;}
static APerformanceHintManager *get(void){gets++;return manager_ready?&manager:NULL;}
static APerformanceHintSession *create(APerformanceHintManager *m,const int32_t *t,size_t n,int64_t p){assert(m==&manager&&*t==42&&n==1&&p>0);creates++;return session_ready?&session:NULL;}
static void *wd_create(void){wd_creates++;return &wd;}
static int dummy(void){return 0;}
static void *dlsym(void *lib,const char *s){assert(lib==&manager);lookups++;if(!strcmp(s,"APerformanceHint_getManager"))return missing?NULL:(void*)get;if(!strcmp(s,"APerformanceHint_createSession"))return (void*)create;if(!strcmp(s,"AWorkDuration_create"))return (void*)wd_create;return (void*)dummy;}
static struct {APerformanceHintManager *(*get)(void);APerformanceHintSession *(*create)(APerformanceHintManager *,const int32_t *,size_t,int64_t);void *update,*report,*set_threads,*report2;void *(*wd_create)(void);void *wd_start,*wd_total,*wd_cpu,*wd_gpu,*increase;} H;
''' + body + r'''
int main(int argc,char **argv){
 if(argc>1){disabled=!strcmp(argv[1],"disabled");missing=!disabled;}
 hint_init(16666667);assert(turbo==1);
 if(disabled||missing){for(int i=0;i<10;i++){now+=60000000000ll;hint_init(16666667);}assert(!gets&&!creates&&loads==(unsigned)!disabled);return 0;}
 assert(gets==1&&!creates&&!g_hint&&loads==1&&wd_creates==1);
 manager_ready=1;
 for(int i=0;i<120;i++)hint_init(16666667);
 assert(gets==1&&!creates);
 now+=1000000000;hint_init(16666667);assert(gets==2&&creates==1&&!g_hint);
 session_ready=1;
 now+=1999999999;hint_init(33333333);assert(creates==1);
 now++;hint_init(33333333);assert(creates==2&&g_hint&&g_hint_target==33333333);
 for(int i=0;i<120;i++)hint_init(16666667);
 assert(creates==2&&loads==1&&wd_creates==1&&turbo==1);
 puts("ADPF retry, accepted target, bounded repeated calls PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function',
                            '-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            for args in ([],['disabled'],['missing']):
                subprocess.run([str(exe),*args],check=True,timeout=5)
        scan=source.split('static void hint_threads_scan(int32_t self) {',1)[1]
        self.assertLess(scan.index('if (!g_hint || !H.set_threads) return;'),scan.index('dm_adpf_scan_request(&g_adpf_scan)'))
