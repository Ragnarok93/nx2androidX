"""GPU writes to descriptor padding must not force unnecessary replay cuts."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class CpuReadyWords(unittest.TestCase):
    def test_strided_readiness(self):
        s=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        def extract(signature):
            i=s.index(signature)
            return s[i:s.index("\n}",i)+2]
        helper=extract("static int cpu_wait_writer(")
        body=extract("void vk_cpu_ready_words(")
        contiguous=extract("void vk_cpu_ready(uint64_t a, uint64_t n) {")
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
typedef struct {uint64_t lo,hi,fence;} gpuw_t;
typedef struct {uint64_t lo,hi;} ubd_t;
static gpuw_t g_gw[128];static size_t g_ngw;
static ubd_t g_ubd[64];static int g_nubd,g_vk_cpu_ready=1;
static uint64_t done,g_fence,g_infl_racy_fence,rlo,rhi;
static int racy,waits,cuts,resumes;
static int pool_cpu_view_racy(uint64_t a,uint64_t n){(void)a;(void)n;return racy;}
static uint64_t guest_memory_done(void){return done;}
static int infl_racy_overlaps(uint64_t a,uint64_t n,uint64_t d){return g_infl_racy_fence>d&&a<rhi&&rlo<a+n;}
#define VK_ERROR_UNKNOWN -13
static void replay_fail(const char *where,int result){(void)where;(void)result;assert(0);}
static int mtl_wait_guest(uint64_t f,uint64_t t){assert(f<=g_fence&&t==UINT64_MAX);done=f;waits++;return 1;}
static uint64_t mtl_sub_commit(void){cuts++;return ++g_fence;}
static void vk_sub_resume(void){resumes++;}
static uint64_t need(uint64_t a,uint64_t n,int strided){
    uint64_t f=done;
    for(size_t i=0;i<g_ngw;i++){
        gpuw_t w=g_gw[i];if(w.fence<=f)continue;
        for(uint64_t j=0;j<n;j++){
            if(strided&&j%8>=4)continue;
            uint64_t b=a+j;if(b<w.lo||b>=w.hi)continue;
            int known=0;for(int k=0;k<g_nubd;k++)if(g_ubd[k].lo<=b&&b<g_ubd[k].hi)known=1;
            if(!known){f=w.fence;break;}
        }
    }return f;
}
''' + helper + "\n" + contiguous + "\n" + body + r'''
static uint32_t rng=1234567;static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
int main(void){
 g_fence=3;g_ngw=1;g_gw[0]=(gpuw_t){104,108,4};
 vk_cpu_ready(100,252);assert(cuts==1&&waits==1&&resumes==1);
 g_fence=3;done=0;cuts=waits=resumes=0;
 vk_cpu_ready_words(100,32);assert(!cuts&&!waits);
 for(unsigned i=0;i<100000;i++){
  g_fence=4;done=rnd()%5;g_ngw=rnd()%64;g_nubd=rnd()%16;waits=cuts=resumes=0;
  for(size_t j=0;j<g_ngw;j++){uint64_t a=100+rnd()%128;g_gw[j]=(gpuw_t){a,a+1+rnd()%32,1+4*j/g_ngw};}
  for(int j=0;j<g_nubd;j++){uint64_t a=100+rnd()%128;g_ubd[j]=(ubd_t){a,a+1+rnd()%40};}
  uint64_t a=100+rnd()%64;uint32_t c=2+rnd()%16;
  uint64_t expected=need(a,8ull*(c-1)+4,1),old=done;
  vk_cpu_ready_words(a,c);assert(done==expected&&waits==(expected>old)&&cuts==0&&resumes==0);
 }
 g_ngw=1;g_nubd=0;g_fence=3;done=0;waits=cuts=resumes=0;
 g_gw[0]=(gpuw_t){108,112,4};vk_cpu_ready_words(100,2);assert(cuts==1&&waits==1&&resumes==1&&done==4);
 done=0;g_fence=3;waits=cuts=resumes=0;g_ngw=0;g_infl_racy_fence=4;rlo=104;rhi=108;
 vk_cpu_ready_words(100,2);assert(cuts==1&&waits==1);
 done=0;g_fence=3;waits=cuts=resumes=0;g_infl_racy_fence=0;g_ngw=1;
 g_gw[0]=(gpuw_t){104,108,4};vk_cpu_ready_words(100,385);assert(cuts==1&&waits==1);
 done=0;g_fence=3;waits=cuts=resumes=0;vk_cpu_ready_words(UINT64_MAX-2,2);assert(!waits&&!cuts);
 puts("100000 randomized strided dependency comparisons, open writer and conservative fallback PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
