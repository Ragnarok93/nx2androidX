"""Landed uniform replacement should not grow the live table or scan live entries to prune."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
class UniformLandCapacity(unittest.TestCase):
    def test_replacement_pruning_and_growth(self):
        s=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        a=s.index('static uint64_t g_infl_racy_lo')
        fn=s[a:s.index('\nint vk_ubd_overlaps',a)]
        fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkBuffer,VkDeviceSize,VkCommandBuffer;
typedef struct {uint64_t srcOffset,dstOffset,size;} VkBufferCopy;
typedef struct {uint64_t lo,hi,fence;const uint8_t *data;uint8_t *own;} ubd_infl_t;
static ubd_infl_t *entries;static int g_ninfl,g_capinfl;
static unsigned probes,allocs,frees,copies,barriers,writes,fail_alloc;
static ubd_infl_t **counted(void){probes++;return &entries;}
#define g_infl (*counted())
static struct {uint64_t lo,hi;VkBuffer sb;VkDeviceSize so;const uint8_t *p;uint8_t *own;} g_ubd[2];
static int g_nubd;int g_x_inflkeep;
static uint64_t done,g_fence=9,g_ubd_landed,g_ubd_gen;
static uint64_t vk_fence_done(void){return done;}
static uint64_t guest_memory_done(void){return done;}
static void *count_realloc(void *p,size_t n){allocs++;return fail_alloc?NULL:realloc(p,n);}
static void count_free(void *p){if(p)frees++;free(p);}
#define VKRED_ONCE(id, ...) ((void)0)
#define realloc count_realloc
#define free count_free
static void vk_img_barrier_all(VkCommandBuffer cb){assert(cb);barriers++;}
static int vk_buf_at(uint64_t a,uint64_t n,VkBuffer*b,VkDeviceSize*o){assert(a&&n);*b=2;*o=a;return 1;}
static void vkCmdCopyBuffer(VkCommandBuffer cb,VkBuffer sb,VkBuffer db,int n,const VkBufferCopy *r){assert(cb&&sb==1&&db==2&&n==1&&r->size==8);copies++;}
static void sub_gpu_wrote(uint64_t a,uint64_t n){assert(a&&n==8);writes++;}
'''
        cases=r'''
#undef g_infl
#undef realloc
#undef free
static void add(uint64_t a){g_nubd=1;g_ubd[0].lo=a;g_ubd[0].hi=a+8;g_ubd[0].sb=1;g_ubd[0].so=0;g_ubd[0].own=malloc(8);assert(g_ubd[0].own);g_ubd[0].p=g_ubd[0].own;}
int main(void){
 g_capinfl=g_ninfl=256;entries=calloc(256,sizeof *entries);assert(entries);
 for(int i=0;i<256;i++){entries[i]=(ubd_infl_t){1000+8u*i,1008+8u*i,9,NULL,malloc(8)};assert(entries[i].own);entries[i].data=entries[i].own;}
 probes=0;infl_prune();unsigned no_retired=probes;assert(g_ninfl==256&&!frees);
 add(1000+8u*64);vk_ubd_land(1);printf("full-table replacement: allocations=%u capacity=%d; no-retirement probes=%u\n",allocs,g_capinfl,no_retired);fflush(stdout);
 assert(!allocs&&g_capinfl==256&&g_ninfl==256&&frees==1);assert(no_retired<=1);
 assert(entries[64].lo==1000+8u*65&&entries[255].lo==1000+8u*64&&entries[255].fence==10);
 assert(copies==1&&writes==1&&barriers==2&&g_ubd_gen==1&&g_ubd_landed==1&&!g_nubd);
 add(9999);vk_ubd_land(1);assert(allocs==1&&g_capinfl==512&&g_ninfl==257);
 done=9;infl_prune();assert(g_ninfl==2&&frees==256&&entries[0].fence==10&&entries[1].lo==9999);
 g_x_inflkeep=1;add(9999);vk_ubd_land(1);assert(g_ninfl==3&&entries[1].lo==9999&&entries[2].lo==9999);
 done=10;infl_prune();assert(!g_ninfl&&frees==259);free(entries);entries=NULL;g_capinfl=0;
 g_fence=10;add(1234);fail_alloc=1;vk_ubd_land(1);
 assert(!entries&&!g_ninfl&&!g_capinfl&&!g_nubd&&frees==260);
 assert(infl_racy_overlaps(1234,8,10)&&!infl_racy_overlaps(1,8,10));
 assert(!infl_racy_overlaps(1234,8,11));
 unsigned attempts=allocs;
 add(4321);vk_ubd_land(1);assert(allocs==attempts);
 assert(infl_racy_overlaps(4321,8,10)&&copies==5&&writes==5);
 done=11;g_fence=11;fail_alloc=0;add(1234);vk_ubd_land(1);
 assert(g_ninfl==1&&entries[0].fence==12&&!infl_racy_overlaps(1234,8,done));
 done=12;infl_prune();free(entries);
 puts("replacement, genuine growth, ordered pruning, keep mode and allocation refusal PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(fixture+fn+'\n'+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
