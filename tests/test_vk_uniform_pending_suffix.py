"""Uniform reads skip a proven disjoint deferred-update suffix."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class UniformPendingSuffix(unittest.TestCase):
    def test_ordered_overlay_and_disjoint_suffix(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        i=source.index("static void ubd_read_pending(")
        body=source[i:source.index("\n}",i)+2]
        body=body.replace("for (int i = pending; i-- > 0;) {","for (int i = pending; i-- > 0;) {\n        ++reverse_visits;")
        # Instrument either implementation so the old code fails the workload assertion.
        for limit in ("pending","last_pending"):
            a=f"for (int i = first; i < {limit}; i++) {{"
            body=body.replace(a,a+" ++forward_visits;")
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#define VKLOG(...) do { (void)cov; } while(0)
static uint64_t done,g_ubd_racy;
static unsigned snapshots,forward_visits,reverse_visits;
static int g_ninfl;
static struct {uint64_t lo,hi,fence;const uint8_t *data;} g_infl[64];
static struct {uint64_t lo,hi;const uint8_t *p;} g_ubd[512];
static uint8_t guest[2048],data[512][2048],actual[2048],expect[2048];
static uint64_t guest_memory_done(void){snapshots++;return done;}
static int vk_gpu_pending(uint64_t a,uint64_t n){(void)a;(void)n;return 0;}
''' + body + r'''
static unsigned rnd_state=19283;
static unsigned rnd(void){rnd_state^=rnd_state<<13;rnd_state^=rnd_state>>17;rnd_state^=rnd_state<<5;return rnd_state;}
static void compare(unsigned pos,unsigned n,int pending){
 uint64_t a=(uintptr_t)guest+pos;
 memcpy(expect,guest+pos,n);
 for(int i=0;i<g_ninfl;i++){
  if(g_infl[i].fence<=done)continue;
  uint64_t lo=g_infl[i].lo>a?g_infl[i].lo:a,hi=g_infl[i].hi<a+n?g_infl[i].hi:a+n;
  if(lo<hi)memcpy(expect+(lo-a),g_infl[i].data+(lo-g_infl[i].lo),hi-lo);
 }
 for(int i=0;i<pending;i++){
  uint64_t lo=g_ubd[i].lo>a?g_ubd[i].lo:a,hi=g_ubd[i].hi<a+n?g_ubd[i].hi:a+n;
  if(lo<hi)memcpy(expect+(lo-a),g_ubd[i].p+(lo-g_ubd[i].lo),hi-lo);
 }
 forward_visits=reverse_visits=snapshots=0;memset(actual,0,sizeof actual);ubd_read_pending(a,n,actual,pending);assert(!memcmp(actual,expect,n)&&snapshots<=1);
}
int main(void){
 uint64_t a=(uintptr_t)guest;
 memset(guest,1,sizeof guest);for(int i=0;i<512;i++)for(unsigned j=0;j<sizeof data[i];j++)data[i][j]=rnd();
 for(int i=0;i<512;i++){g_ubd[i].lo=a+64+i;g_ubd[i].hi=a+65+i;g_ubd[i].p=data[i];}
 compare(0,4,512);printf("disjoint: reverse=%u forward=%u\n",reverse_visits,forward_visits);fflush(stdout);assert(reverse_visits==512&&forward_visits==0);
 g_ubd[3].lo=a+2;g_ubd[3].hi=a+3;compare(0,4,512);assert(forward_visits==4);
 g_ubd[2].lo=a;g_ubd[2].hi=a+4;compare(0,4,512);assert(forward_visits==1&&reverse_visits==510);
 for(unsigned t=0;t<20000;t++){
  g_ninfl=rnd()%64;int pending=rnd()%513;done=rnd()%20;
  for(int i=0;i<g_ninfl;i++){unsigned lo=rnd()%2048,n=1+rnd()%(2048-lo);g_infl[i].lo=a+lo;g_infl[i].hi=a+lo+n;g_infl[i].fence=i/4+1;g_infl[i].data=data[i];}
  for(int i=0;i<pending;i++){unsigned lo=rnd()%2048,n=1+rnd()%(2048-lo);g_ubd[i].lo=a+lo;g_ubd[i].hi=a+lo+n;g_ubd[i].p=data[i];}
  unsigned lo=rnd()%2048;compare(lo,1+rnd()%(2048-lo),pending);
 }
 puts("20000 ordered byte-oracle cases PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2",
                "-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
