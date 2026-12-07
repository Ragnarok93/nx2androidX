"""GPU write history coalesces exact same-fence ranges without losing dependencies."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class GpuWriteCoalescing(unittest.TestCase):
    def test_fence_scoped_range_union(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        start=source.index("void vk_gpu_wrote(uint64_t a, uint64_t n) {")
        fn=source[start:source.index("\n}",start)+2]
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
typedef struct {uint64_t lo,hi,fence;} gpuw_t;
static gpuw_t *g_gw; static size_t g_ngw,g_cgw;
static uint64_t g_fence,done;
static unsigned writes;
static uint64_t guest_memory_done(void){return done;}
static void die(const char *msg){fprintf(stderr,"%s\n",msg);abort();}
static void sub_gpu_wrote(uint64_t a,uint64_t n){assert(n && a<=UINT64_MAX-n);writes++;}
''' + fn + r'''
static unsigned pending(uint64_t a,uint64_t n){for(size_t i=g_ngw;i-->0&&g_gw[i].fence>done;)if(g_gw[i].lo<a+n&&a<g_gw[i].hi)return 1;return 0;}
int main(void){
 for(unsigned i=0;i<10000;i++)vk_gpu_wrote(4096+64ull*i,64);
 printf("10000 adjacent writes: %zu entries, %zu capacity\n",g_ngw,g_cgw);fflush(stdout);
 assert(g_ngw==1&&g_gw[0].lo==4096&&g_gw[0].hi==644096&&writes==10000);
 vk_gpu_wrote(4096,64);assert(writes==10000);vk_gpu_wrote(644100,4);assert(g_ngw==2&&!pending(644096,4));
 ++g_fence;vk_gpu_wrote(4096,64);assert(g_ngw==3&&g_gw[2].fence==2);done=1;assert(pending(4096,64)&&!pending(4160,64));
 free(g_gw);g_gw=NULL;g_ngw=g_cgw=0;g_fence=done=0;
 unsigned char ref[8][128]={0};uint32_t rng=7;
 for(unsigned f=0;f<8;f++) {g_fence=f;for(unsigned i=0;i<300;i++){rng=rng*1664525u+1013904223u;unsigned a=(rng>>16)%128; rng=rng*1664525u+1013904223u;unsigned n=1+((rng>>16)% (128-a));vk_gpu_wrote(a,n);memset(ref[f]+a,1,n);}}
 for(done=0;done<=8;done++)for(unsigned a=0;a<128;a++)for(unsigned n=1;n<=128-a;n++){unsigned want=0;for(unsigned f=done;f<8;f++)for(unsigned j=a;j<a+n;j++)want|=ref[f][j];assert(pending(a,n)==want);}
 free(g_gw);puts("exact fence-scoped union and randomized byte coverage PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined",
                            "-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_bridge_write_and_exact_per_fence_coverage(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        start=source.index("void vk_gpu_wrote(uint64_t a, uint64_t n) {")
        fn=source[start:source.index("\n}",start)+2]
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
typedef struct {uint64_t lo,hi,fence;} gpuw_t;
static gpuw_t *g_gw; static size_t g_ngw,g_cgw;
static uint64_t g_fence,done,last_a,last_n;
static unsigned writes;
static uint64_t guest_memory_done(void){return done;}
static void die(const char *msg){fprintf(stderr,"%s\n",msg);abort();}
static void sub_gpu_wrote(uint64_t a,uint64_t n){assert(n && a<=UINT64_MAX-n);writes++;last_a=a;last_n=n;}
''' + fn + r'''
static void reset(void){free(g_gw);g_gw=NULL;g_ngw=g_cgw=0;g_fence=done=writes=0;}
static uint32_t rng=7;
static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
static void check(const unsigned char ref[8][128]){
 unsigned char observed[8][128]={0};
 for(size_t i=0;i<g_ngw;i++){
  gpuw_t w=g_gw[i];assert(w.fence>=1&&w.fence<=8&&w.lo<w.hi&&w.hi<=128);
  if(i)assert(g_gw[i-1].fence<=w.fence);
  for(size_t j=0;j<i;j++)if(g_gw[j].fence==w.fence)assert(g_gw[j].hi<w.lo||w.hi<g_gw[j].lo);
  if(w.fence>done)memset(observed[w.fence-1]+w.lo,1,w.hi-w.lo);
 }
 for(unsigned f=done;f<8;f++)assert(!memcmp(ref[f],observed[f],128));
}
int main(void){
 vk_gpu_wrote(0,4);g_fence=1;
 for(unsigned i=0;i<1024;i++)vk_gpu_wrote(4096+8ull*i,4);
 size_t before=g_ngw;vk_gpu_wrote(4100,8184);
 printf("bridge: current-fence records %zu -> %zu, prior fence preserved\n",before-1,g_ngw-1);fflush(stdout);
 assert(g_ngw==2&&g_gw[0].fence==1&&g_gw[0].lo==0&&g_gw[0].hi==4);
 assert(g_gw[1].lo==4096&&g_gw[1].hi==12284&&g_gw[1].fence==2);
 assert(writes==1026&&last_a==4100&&last_n==8184);
 vk_gpu_wrote(5000,4);assert(writes==1026&&g_ngw==2);
 reset();vk_gpu_wrote(UINT64_MAX-4,4);vk_gpu_wrote(UINT64_MAX-8,4);assert(g_ngw==1&&g_gw[0].hi==UINT64_MAX);vk_gpu_wrote(UINT64_MAX,1);vk_gpu_wrote(0,0);assert(writes==2);reset();
 for(unsigned trial=0;trial<250;trial++){
  unsigned char ref[8][128]={0};
  for(unsigned f=0;f<8;f++){
   g_fence=f;done=rnd()%(f+1);
   for(unsigned i=0;i<50;i++){
    unsigned a=rnd()%128,n=1+rnd()%((128-a)<12?(128-a):12);
    vk_gpu_wrote(a,n);memset(ref[f]+a,1,n);check(ref);
   }
  }
  reset();
 }
 puts("100000 insertions: exact per-fence byte coverage, canonical disjoint ranges, order PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined",
                            "-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_retired_prefix_and_bounded_capacity(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        start=source.index("void vk_gpu_wrote(uint64_t a, uint64_t n) {")
        fn=source[start:source.index("\n}",start)+2]
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
typedef struct {uint64_t lo,hi,fence;} gpuw_t;
static gpuw_t *g_gw; static size_t g_ngw,g_cgw;
static uint64_t g_fence,done;
static unsigned writes,fail_shrink;
static uint64_t guest_memory_done(void){return done;}
static void die(const char *msg){fprintf(stderr,"%s\n",msg);abort();}
static void sub_gpu_wrote(uint64_t a,uint64_t n){assert(n&&a<=UINT64_MAX-n);writes++;}
static void *test_realloc(void *p,size_t n){if(fail_shrink&&n<g_cgw*sizeof *g_gw)return NULL;return realloc(p,n);}
#define realloc test_realloc
''' + fn + r'''
#undef realloc
static void reset(void){free(g_gw);g_gw=NULL;g_ngw=g_cgw=0;g_fence=done=writes=fail_shrink=0;}
static void seed(size_t n,size_t capacity,size_t retired){reset();g_gw=malloc(capacity*sizeof *g_gw);assert(g_gw);g_cgw=capacity;g_ngw=n;g_fence=2;done=1;for(size_t i=0;i<n;i++)g_gw[i]=(gpuw_t){i*8,i*8+4,i<retired?1:2};}
int main(void){
 seed(6000,8192,5900);vk_gpu_wrote(100000,4);printf("history after retired burst: %zu records, capacity %zu\n",g_ngw,g_cgw);fflush(stdout);assert(g_ngw==101&&g_cgw==512);for(size_t i=0;i<100;i++)assert(g_gw[i].lo==(5900+i)*8&&g_gw[i].fence==2);assert(g_gw[100].fence==3&&writes==1);
 seed(6000,8192,5900);fail_shrink=1;vk_gpu_wrote(100000,4);assert(g_ngw==101&&g_cgw==8192);fail_shrink=0;
 seed(512,512,4);vk_gpu_wrote(100000,4);assert(g_ngw==509&&g_cgw==512&&g_gw[0].lo==32);
 seed(512,512,0);vk_gpu_wrote(100000,4);assert(g_ngw==513&&g_cgw==1024);
 seed(6000,8192,1000);vk_gpu_wrote(100000,4);assert(g_ngw==6001&&g_cgw==8192);
 for(size_t i=0;i<10000;i++){size_t n=512+i%512,retired=i%(n+1);seed(n,1024,retired);vk_gpu_wrote(100000,4);size_t removed=retired>n/2?retired:0;assert(g_ngw==n-removed+1);for(size_t j=0;j<n-removed;j++)assert(g_gw[j].lo==(j+removed)*8&&g_gw[j].fence==(j+removed<retired?1u:2u));assert(g_gw[g_ngw-1].fence==3);}
 reset();puts("10000 reclamation cases and growth/shrink failure PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined",
                            "-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
