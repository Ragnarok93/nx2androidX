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
static uint64_t vk_fence_done(void){return done;}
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
