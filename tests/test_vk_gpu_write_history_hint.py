"""Repeated GPU write declarations avoid scans without weakening live coverage."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class GpuWriteHistoryHint(unittest.TestCase):
    def test_repeated_ranges_and_randomized_live_coverage(self):
        src=(A/'gfx_vk_core.c').read_text()
        a=src.index('void vk_gpu_wrote(uint64_t a, uint64_t n) {')
        fn=src[a:src.index('\n}',a)+2]
        fn=fn.replace('        gpuw_t w = g_gw[i];','        gpuw_t w = g_gw[i];\n        probes++;')
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
typedef struct {uint64_t lo,hi,fence;} gpuw_t;
static gpuw_t *g_gw;static size_t g_ngw,g_cgw;static uint64_t g_fence,done,probes,writes;
static uint64_t guest_memory_done(void){return done;}
static void die(const char *s){fputs(s,stderr);abort();}
static void sub_gpu_wrote(uint64_t a,uint64_t n){assert(n&&a<=UINT64_MAX-n);writes++;}
'''+fn+r'''
static void reset(void){free(g_gw);g_gw=NULL;g_ngw=g_cgw=0;g_fence=done=writes=0;}
static uint32_t rng=9;static unsigned rnd(void){rng=rng*1664525u+1013904223u;return rng>>8;}
int main(void){
 for(unsigned i=0;i<64;i++)vk_gpu_wrote(0x10000+256ull*i,64);
 probes=0;
 for(unsigned r=0;r<1000;r++)for(unsigned i=0;i<64;i++)vk_gpu_wrote(0x10000+256ull*i,64);
 printf("history scan probes: %llu\n",(unsigned long long)probes);fflush(stdout);
 assert(g_ngw==64&&writes==64&&probes<10000);
 for(unsigned trial=0;trial<400;trial++){
  reset();unsigned char want[4][256]={0};
  for(unsigned f=0;f<4;f++){g_fence=f;done=f?f-1:0;
   for(unsigned i=0;i<100;i++){
    unsigned a=rnd()%256,n=1+rnd()%12;if(n>256-a)n=256-a;
    vk_gpu_wrote(a,n);memset(want[f]+a,1,n);
    unsigned char got[4][256]={0};
    for(size_t j=0;j<g_ngw;j++){gpuw_t w=g_gw[j];assert(w.fence&&w.fence<=4&&w.hi<=256&&w.lo<w.hi);if(w.fence>done)memset(got[w.fence-1]+w.lo,1,w.hi-w.lo);}
    for(unsigned k=done;k<4;k++)assert(!memcmp(got[k],want[k],256));
   }
  }
 }
 reset();puts("160000 randomized insertions preserve exact live coverage PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
