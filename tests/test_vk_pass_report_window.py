"""A completion arriving during report emission must survive the window rollover."""
import unittest
import subprocess
import tempfile
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]

class PassWindow(unittest.TestCase):
    def test_completion_during_report_is_not_erased(self):
        s=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        start=s.index("void vk_pass_report(void) {")
        body=s[start:s.index("\n}",start)+2]
        code=r'''
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <pthread.h>
enum {FPASSQ=512,PT_DISPATCH=99};
typedef struct {uint32_t w,h,fmt,draws,fidx;} pass_meta;
static double g_pacc[FPASSQ]; static uint32_t g_pcnt[FPASSQ]; static pass_meta g_plast[FPASSQ]; static int g_pmax;
static pthread_mutex_t g_pass_stats_mu=PTHREAD_MUTEX_INITIALIZER;
uint64_t g_nvn_discards[2];
static int pass_times_on(void){return 1;}
static void *producer(void *arg){
    (void)arg;
    pthread_mutex_lock(&g_pass_stats_mu);
    g_pacc[1]+=7;g_pcnt[1]++;g_plast[1]=(pass_meta){1920,1080,1,4,1};g_pmax=2;
    pthread_mutex_unlock(&g_pass_stats_mu);
    return NULL;
}
static char report[3000];static int injected;
static void log_report(const char *fmt,const char *b){
    (void)fmt;snprintf(report,sizeof report,"%s",b);
    if(!injected++){pthread_t t;assert(!pthread_create(&t,NULL,producer,NULL));assert(!pthread_join(t,NULL));}
}
#define VKLOG log_report
'''+body+r'''
int main(void){
    g_pacc[0]=2;g_pcnt[0]=1;g_plast[0]=(pass_meta){1280,720,1,3,0};g_pmax=1;
    vk_pass_report();assert(strstr(report,"#0 2.00 ms"));assert(!strstr(report,"#1"));
    vk_pass_report();assert(strstr(report,"#1 7.00 ms"));assert(!strstr(report,"#0"));
    vk_pass_report();assert(!strstr(report,"#1"));
}
'''
        with tempfile.TemporaryDirectory() as d:
            c=Path(d)/"window.c";c.write_text(code);exe=c.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-pthread",str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
