"""A recent deferred whole-read cover bypasses GPU history without changing waits."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
class CpuReadyCover(unittest.TestCase):
    def test_wait_equivalence_and_fast_path(self):
        s=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        i=s.index("void vk_cpu_ready(uint64_t a, uint64_t n) {")
        fn=s[i:s.index("\n}",i)+2]
        h=s.index("static int cpu_wait_writer(")
        helper=s[h:s.index("\n}",h)+2]
        a=fn.index("    if (!g_ngw || g_gw[g_ngw-1].fence <= done) return;")
        b=fn.index("    // Appends and compaction preserve fence order.")
        self.assertLess(fn.index("if (infl_racy_overlaps("),a)
        original=fn[:a]+fn[b:]
        def instrument(body,name):
            return body.replace("void vk_cpu_ready(", "static void "+name+"(").replace(
                "        const gpuw_t *w = &g_gw[i];","        ++visits;\n        const gpuw_t *w = &g_gw[i];").replace(
                "        const ubd_t *k = &g_ubd[--j];","        ++probes;\n        const ubd_t *k = &g_ubd[--j];")
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef struct {uint64_t lo,hi,fence;} gpuw_t;
typedef struct {uint64_t lo,hi;} ubd_t;
static gpuw_t history[2048],*g_gw=history;
static size_t g_ngw; static ubd_t g_ubd[512];static int g_nubd,g_vk_cpu_ready=1;
static uint64_t done,g_fence,g_infl_racy_fence,racy_lo,racy_hi;
static unsigned waits,cuts,resumes;static uint64_t visits,probes;
static int pool_cpu_view_racy(uint64_t a,uint64_t n){(void)a;(void)n;return 0;}
static uint64_t guest_memory_done(void){return done;}
static int infl_racy_overlaps(uint64_t a,uint64_t n,uint64_t d){return g_infl_racy_fence>d&&a<racy_hi&&racy_lo<a+n;}
#define VK_ERROR_UNKNOWN -13
static void replay_fail(const char *where,int result){(void)where;(void)result;assert(0);}
static int mtl_wait_guest(uint64_t f,uint64_t timeout){assert(timeout==UINT64_MAX&&f<=g_fence);done=f;waits++;return 1;}
static uint64_t mtl_sub_commit(void){cuts++;g_nubd=0;return ++g_fence;}
static void vk_sub_resume(void){resumes++;}
''' + helper + "\n" + instrument(original,"old_ready") + "\n" + instrument(fn,"new_ready") + r'''
static uint32_t rng=1234567;static uint32_t rand32(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
int main(void){
 g_ngw=2048;g_fence=3;g_nubd=1;g_ubd[0]=(ubd_t){100,108};
 for(size_t i=0;i<g_ngw;i++)g_gw[i]=(gpuw_t){100,104,4};
 old_ready(100,8);uint64_t before=visits;visits=0;new_ready(100,8);
 printf("covered read: history visits %llu -> %llu; recent probes %llu\n",(unsigned long long)before,(unsigned long long)visits,(unsigned long long)probes);
 assert(before==2048&&!visits&&probes==1&&!waits);
 for(unsigned i=0;i<100000;i++){
  g_fence=4;done=rand32()%5;g_ngw=rand32()%64;g_nubd=rand32()%16;g_infl_racy_fence=rand32()%6;racy_lo=rand32()%120;racy_hi=racy_lo+1+rand32()%24;
  for(size_t j=0;j<g_ngw;j++){uint64_t a=rand32()%128;g_gw[j]=(gpuw_t){a,a+1+rand32()%32,1+4*j/(g_ngw?g_ngw:1)};}
  for(int j=0;j<g_nubd;j++){uint64_t a=rand32()%128;g_ubd[j]=(ubd_t){a,a+1+rand32()%40};}
  uint64_t a=rand32()%128,n=1+rand32()%32,od=done,of=g_fence;int on=g_nubd;waits=cuts=resumes=0;old_ready(a,n);unsigned ow=waits,oc=cuts,orr=resumes;uint64_t result=done,rf=g_fence;int rn=g_nubd;
  done=od;g_fence=of;g_nubd=on;waits=cuts=resumes=0;new_ready(a,n);assert(done==result&&g_fence==rf&&g_nubd==rn&&waits==ow&&cuts==oc&&resumes==orr);
 }
 puts("100000 randomized readiness comparisons PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror",
                "-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
