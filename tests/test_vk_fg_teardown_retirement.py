"""Never release or replace a live FG graph after unproven queue retirement."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class FGTeardownRetirement(unittest.TestCase):
    def test_failed_idle_preserves_graph_and_prevents_rebuild(self):
        source = (ROOT/'dm_framegen.c').read_text()
        start = source.index('static int teardown(void)') if 'static int teardown(void)' in source else source.index('static void teardown(void)')
        teardown = source[start:source.index("// A generated frame's own image", start)]
        start = source.index('static int rebuild(VkExtent2D e, int flow)')
        rebuild = source[start:source.index('// Revalidate before transferring old ownership', start)]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
#define NFG 3
#define LSFG_MAX_GENERATIONS 2
#define VK_SUCCESS 0
#define VK_NULL_HANDLE 0
#define VK_ERROR_DEVICE_LOST -4
typedef int VkResult;
typedef unsigned VkImage;
typedef struct { unsigned width,height; } VkExtent2D;
static _Atomic int g_retirement_failed,g_state;
static unsigned waits,releases,clears,freed,created;
static VkResult idle_result;
static struct {
    int upward_measure,cold_job,cold,cold_init,graph,auto_applied,pacer,mods,state,flow;
    void *chain;VkExtent2D ext;
    unsigned out[LSFG_MAX_GENERATIONS],out_view[LSFG_MAX_GENERATIONS],out_mem[LSFG_MAX_GENERATIONS];
    struct { int pending; unsigned fence; } fr[NFG];
    uint64_t active_published_ns,count;unsigned warm_streak;double out_period,longer_since;
} F;
static pthread_mutex_t qmu=PTHREAD_MUTEX_INITIALIZER;
static struct { pthread_mutex_t *qmu;unsigned q,dev; } V={&qmu,1,1};
static VkResult wait(unsigned q) { assert(q);++waits;return idle_result; }
static void destroy(unsigned dev,unsigned obj,void *p) { assert(dev&&obj&&!p);++freed; }
static struct { VkResult (*vkQueueWaitIdle)(unsigned);void (*vkDestroyImageView)(unsigned,unsigned,void*),(*vkDestroyImage)(unsigned,unsigned,void*),(*vkFreeMemory)(unsigned,unsigned,void*); } vk={wait,destroy,destroy,destroy};
static void fg_timing_invalidate(void) {}
static void lsfg_graph_measure_drain(int *p) { (void)p; }
static void lsfg_graph_job_drain(int *p) { (void)p; }
static void vk_fg_fence_retired(unsigned f) { assert(f);++releases; }
static void lsfg_graph_owner_clear_idle(int *p) { (void)p;++clears; }
static void lsfg_chain_free(void *p) { if(p)++freed; }
static void lsfg_pacer_reset(int *p) { *p=0; }
static void unavailable(const char *why,const char *arg) { (void)why;(void)arg;F.state=-1;atomic_store(&g_state,-1); }
#define VRED(...) ((void)0)
#define VLOG(...) ((void)t0)
static int out_new(VkExtent2D e,int i,unsigned *view) { (void)e;++created;F.out[i]=30+i;*view=40+i;return 1; }
static double mono_s(void) { return 1.; }
static void *lsfg_chain_new(int *mods,VkExtent2D e,float flow,VkImage *imgs,unsigned *views) { (void)mods;(void)e;(void)flow;(void)imgs;(void)views;return (void*)2; }
'''+teardown+rebuild+r'''
static void setup(void) {
    memset(&F,0,sizeof F);F.chain=(void*)1;F.graph=1;F.cold=3;F.active_published_ns=42;
    F.out[0]=10;F.out_view[0]=11;F.out_mem[0]=12;F.fr[0].pending=1;F.fr[0].fence=99;
    waits=releases=clears=freed=created=0;atomic_store(&g_retirement_failed,0);atomic_store(&g_state,1);
}
int main(int argc,char **argv) {
    (void)argv;(void)unavailable;
    setup();idle_result=VK_ERROR_DEVICE_LOST;
    if(argc>1) {
        teardown();assert(waits==1&&!releases&&!clears&&!freed&&F.chain==(void*)1&&F.out[0]==10);
        assert(F.out_view[0]==11&&F.out_mem[0]==12&&F.cold==3&&F.active_published_ns==42);
        assert(atomic_load(&g_retirement_failed)&&atomic_load(&g_state)==-1);
        return 0;
    }
    assert(!rebuild((VkExtent2D){1920,1080},50));
    assert(waits==1&&!releases&&!clears&&!freed&&!created&&F.chain==(void*)1&&F.out[0]==10);
    setup();idle_result=VK_SUCCESS;
    assert(rebuild((VkExtent2D){1920,1080},50));
    assert(waits==1&&releases==1&&clears==1&&freed==4&&created==LSFG_MAX_GENERATIONS);
    assert(F.chain==(void*)2&&!atomic_load(&g_retirement_failed));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c';src.write_text(code);exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',str(src),'-o',str(exe)],check=True)
            for args in ([str(exe)], [str(exe),'teardown']):
                with self.subTest(args=args[1:]):
                    result=subprocess.run(args,capture_output=True,text=True,timeout=10)
                    self.assertEqual(result.returncode,0,result.stderr)
