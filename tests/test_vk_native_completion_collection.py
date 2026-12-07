"""Existing timing-fence proof must also retire native backing consumers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class NativeCompletionCollection(unittest.TestCase):
    def test_existing_completion_polls_release_only_signalled_native_consumers(self):
        def extract(path, start, end):
            src = (ROOT/path).read_text()
            a = src.index(start)
            return src[a:src.index(end, a)]
        present = extract('gfx_vk_present.c', 'static void present_cost_collect(void)',
                          'static uint64_t present_fg_compose_cost(')
        fg = extract('dm_framegen.c', 'static void fg_timing_collect_idle(void)',
                     'static void fg_timing_stamp(')
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>
#include <pthread.h>
#define VK_SUCCESS 0
#define VK_TRUE 1
#define DM_PRESENT_GPU_SLOTS 3
#define NFG 3
typedef unsigned VkFence;
typedef struct vk_rs_variant { unsigned image,memory,format,aspect,layout; uint32_t logical_w,logical_h; _Atomic unsigned refs; } vk_rs_variant;
typedef struct { unsigned img,fmt,aspect,layout,w,h,d,layers,levels,samples,usage,vtype; vk_rs_variant *present_backing; } vkimg_t;
static _Atomic unsigned destroyed;
static void vk_rs_variant_destroy(vk_rs_variant *v) { if(v && atomic_fetch_sub(&v->refs,1)==1) atomic_fetch_add(&destroyed,1); }
#include "gfx_vk_native_present.h"
static vk_native_present_consumers g_native_consumers;
static struct { unsigned dev; } V;
static unsigned ready,polls,reads;
static int vkWaitForFences(unsigned dev,unsigned n,const VkFence *f,unsigned all,uint64_t timeout) {
    (void)dev;assert(n==1&&all==VK_TRUE&&!timeout);++polls;return (ready&(1u<<*f))?0:1;
}
static struct { int (*vkWaitForFences)(unsigned,unsigned,const VkFence*,unsigned,uint64_t); } vk={vkWaitForFences};
static int g_pres_cost_queries=1;
static VkFence g_pfence[]={1,2,3};
static unsigned g_present_fence_ready;
static struct { uint64_t slot_ticket[3]; } g_pres_cost={{100,101,0}};
static void present_cost_retire(unsigned slot) { ++reads;g_pres_cost.slot_ticket[slot]=0; }
typedef struct { uint64_t serial; int valid; } Timing;
static struct { Timing timing_pending[NFG],timing_latest; struct { VkFence fence; int pending; } fr[NFG]; } F;
static struct { Timing timing; } fg_decision;
void vk_fg_fence_retired(VkFence fence) { vk_native_present_retire(&g_native_consumers,fence); }
static void fg_timing_read(unsigned slot) { ++reads;F.timing_latest=F.timing_pending[slot];F.timing_pending[slot]=(Timing){0}; }
'''+present+fg+r'''
static void *cache_retire(void *arg) { vk_rs_variant_destroy(arg);return NULL; }
int main(void) {
    vk_rs_variant a={.refs=1},b={.refs=1},c={.refs=1},d={.refs=1};
    assert(vk_native_present_submit(&g_native_consumers,1,&a));
    assert(vk_native_present_submit(&g_native_consumers,2,&b));
    assert(vk_native_present_submit(&g_native_consumers,4,&c));
    assert(vk_native_present_submit(&g_native_consumers,5,&d));
    pthread_t worker;
    assert(!pthread_create(&worker,NULL,cache_retire,&a));
    ready=1u<<1;present_cost_collect();assert(!pthread_join(worker,NULL));
    assert(polls==2&&reads==1&&atomic_load(&destroyed)==1);
    assert(atomic_load(&b.refs)==2);
    assert(g_present_fence_ready==1u);
    vk_rs_variant_destroy(&b);ready|=1u<<2;present_cost_collect();
    assert(polls==3&&reads==2&&atomic_load(&destroyed)==2);
    assert(g_present_fence_ready==3u);
    present_cost_collect();assert(polls==3&&reads==2);
    // FG idle timing collection must not reset or consume the command slot.
    F.fr[0].fence=4;F.fr[0].pending=1;F.timing_pending[0]=(Timing){1,1};
    F.fr[1].fence=5;F.fr[1].pending=1;F.timing_pending[1]=(Timing){2,1};
    vk_rs_variant_destroy(&c);vk_rs_variant_destroy(&d);
    fg_timing_collect_idle();assert(polls==4&&reads==2&&atomic_load(&destroyed)==2);
    ready|=1u<<4;fg_timing_collect_idle();
    assert(polls==5&&reads==3&&atomic_load(&destroyed)==3&&F.fr[0].pending&&fg_decision.timing.serial==1);
    // The later reuse callback is idempotent before a new submit.
    vk_fg_fence_retired(4);assert(atomic_load(&destroyed)==3);
    ready|=1u<<5;fg_timing_collect_idle();
    assert(polls==6&&reads==4&&atomic_load(&destroyed)==4&&F.fr[1].pending);
    fg_timing_collect_idle();assert(polls==6);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c';src.write_text(code);exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',
                            '-I',str(ROOT),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
