"""Only physically identical covered pending writes may be elided at landing."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
class UniformLandingElision(unittest.TestCase):
    def test_ordered_landing_and_alias_guards(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        start=source.index("void vk_ubd_land(VkCommandBuffer cb) {")
        start=source.index("    if (!g_nubd) return;",start)
        prefix=source[start:source.index("    infl_prune();",start)+len("    infl_prune();")]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
static struct {uint64_t lo,hi;const uint8_t *p;uint8_t *own;} g_ubd[512];
typedef uint64_t VkBuffer,VkDeviceSize;
static int g_nubd,mapping;
static int vk_buf_at(uint64_t a,uint64_t n,VkBuffer *b,VkDeviceSize *o){*b=1;*o=a;if(mapping==1&&n==16)*b=2;if(mapping==2&&n==64)return 0;if(mapping==3&&n==16)*o=a+8;return 1;}
static unsigned allocs,frees,prunes;
static uint8_t scratch[512][128],reference[128],actual[128];
static void tracked_free(void *p){if(p)++frees;free(p);}
static void infl_prune(void){++prunes;}
#define free tracked_free
static void prune(void){
''' + prefix + r'''
}
#undef free
static void add(unsigned lo,unsigned n,uint8_t value,int heap){int i=g_nubd++;assert(i<512&&n&&lo+n<=128);memset(scratch[i],value,n);uint8_t *own=heap?malloc(n):NULL;if(own){++allocs;memcpy(own,scratch[i],n);}g_ubd[i].lo=lo;g_ubd[i].hi=lo+n;g_ubd[i].p=own?own:scratch[i];g_ubd[i].own=own;memset(reference+lo,value,n);}
static void reset(void){for(int i=0;i<g_nubd;i++)tracked_free(g_ubd[i].own);g_nubd=0;memset(reference,0,sizeof reference);assert(allocs==frees);}
static void check(void){memset(actual,0,sizeof actual);for(int i=0;i<g_nubd;i++)memcpy(actual+g_ubd[i].lo,g_ubd[i].p,g_ubd[i].hi-g_ubd[i].lo);assert(!memcmp(actual,reference,sizeof actual));}
int main(void){
 add(8,16,1,1);add(16,16,2,1);add(0,64,3,1);prune();check();
 assert(g_nubd==1&&frees==2&&scratch[0][0]==1&&scratch[1][0]==2);reset();
 add(0,16,1,0);add(8,16,2,1);prune();check();assert(g_nubd==2);reset();
 add(0,4,1,1);for(int i=0;i<8;i++)add(64+i,1,2,0);add(0,8,3,1);prune();check();assert(g_nubd==10);reset();
 for(mapping=1;mapping<=3;mapping++){add(8,16,1,1);add(0,64,3,1);prune();assert(g_nubd==2);reset();}mapping=0;
 uint32_t rng=7;
 for(int t=0;t<10000;t++){int count=1+t%96;for(int i=0;i<count;i++){rng=rng*1664525u+1013904223u;unsigned lo=(rng>>16)%128;rng=rng*1664525u+1013904223u;unsigned n=1+(rng>>16)%(128-lo);add(lo,n,(uint8_t)(i+1),i%2);}prune();check();reset();}
 assert(allocs==frees);printf("10000 ordered landing comparisons; %u allocations, %u frees PASS\n",allocs,frees);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
    def test_resolved_destinations_used_for_emission(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        body=source.split("void vk_ubd_land(VkCommandBuffer cb) {",1)[1].split("\n}",1)[0]
        self.assertEqual(body.count("vk_buf_at("),1)
        self.assertIn("vkCmdCopyBuffer(cb, g_ubd[i].sb, dst[i], count, r)",body)
        self.assertIn("sub_gpu_wrote(g_ubd[i].lo, g_ubd[i].hi - g_ubd[i].lo)",body)
        self.assertEqual(body.count("vk_img_barrier_all(cb)"),2)
