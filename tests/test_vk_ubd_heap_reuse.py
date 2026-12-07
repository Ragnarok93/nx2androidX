"""Pending exact-range supersession reuses only the CPU-side heap allocation."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gfx_vk_ubd_changes.h"
static vk_ubd_changes g_ubd_changes;
typedef uint64_t VkBuffer, VkDeviceSize;
typedef struct {uint64_t lo,hi;VkBuffer sb;VkDeviceSize so;const uint8_t *p;uint8_t *own;} ubd_t;
enum {UBD_MAX=4};
static ubd_t g_ubd[UBD_MAX];static int g_nubd,g_ubd_heap=1;
static uint64_t g_ubd_gen=1,g_ubd_superseded;
static unsigned allocations,frees,scratch_calls,lands;
static uint8_t scratch[16][8192];
static void *tracked_malloc(size_t n){allocations++;return malloc(n);}
static void tracked_free(void *p){if(p)frees++;free(p);}
static int vk_buf_at(uint64_t a,uint64_t n,VkBuffer *b,VkDeviceSize *o){(void)n;*b=1;*o=0;return a!=0;}
static void *vk_scratch(uint64_t n,uint64_t align,VkBuffer *b,VkDeviceSize *o){assert(n<=8192&&scratch_calls<16&&align==4);*b=2;*o=scratch_calls*8192;return scratch[scratch_calls++];}
static void vk_end_pass_land(void){lands++;for(int i=0;i<g_nubd;i++)tracked_free(g_ubd[i].own);g_nubd=0;g_ubd_gen++;}
#define malloc tracked_malloc
#define free tracked_free
#define VKRED_ONCE(...) ((void)0)
'''
CASES = r'''
int main(void){
    uint8_t a[8192],b[8192];memset(a,0x11,sizeof a);memset(b,0x22,sizeof b);
    vk_sub_update(100,a,64);assert(g_nubd==1&&allocations==1&&frees==0);
    uint8_t *owner=g_ubd[0].own;
    vk_sub_update(104,a,16);assert(g_nubd==2&&allocations==2);
    vk_sub_update(100,b,64);
    assert(g_nubd==2&&g_ubd[0].lo==104&&g_ubd[1].lo==100);
    assert(g_ubd[1].own==owner&&allocations==2&&frees==0);
    assert(g_ubd[1].p[0]==0x22&&scratch[0][0]==0x11&&scratch[2][0]==0x22);
    assert(g_ubd[1].so==2*8192&&g_ubd_superseded==1&&g_ubd_gen==4);
    assert(!vk_ubd_changes_disjoint(&g_ubd_changes,1,4,100,64));
    assert(vk_ubd_changes_disjoint(&g_ubd_changes,1,4,200,8));
    g_ubd_heap=0;vk_sub_update(100,a,64);
    assert(!g_ubd[1].own&&g_ubd[1].p==scratch[3]&&frees==1);
    g_ubd_heap=1;vk_sub_update(100,b,64);
    assert(g_ubd[1].own&&allocations==3);
    vk_sub_update(200,a,4097);assert(!g_ubd[2].own&&allocations==3);
    vk_sub_update(300,a,32);assert(g_nubd==4&&allocations==4);
    vk_sub_update(400,b,32);assert(lands==1&&g_nubd==1&&allocations==5&&frees==4);
    vk_end_pass_land();assert(allocations==frees);
    vk_sub_update(0,a,64);vk_sub_update(100,a,0);assert(g_nubd==0&&scratch_calls==8);
    return 0;
}
'''

class UbdHeapReuse(unittest.TestCase):
    def test_reuse_and_lifetime(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        start=source.index('void vk_sub_update(uint64_t dst, const void *data, uint64_t n) {')
        fn=source[start:source.index('\n}',start)+2]
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(FIXTURE+fn+CASES)
            exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
