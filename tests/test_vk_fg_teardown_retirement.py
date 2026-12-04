"""Never release or replace a live FG graph after unproven queue retirement."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class FGTeardownRetirement(unittest.TestCase):
    def test_failed_idle_preserves_graph_and_prevents_rebuild(self):
        source = (ROOT/'dm_framegen.c').read_text()
        start = source.index('static VkResult fg_queue_retirement(')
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
#define VK_TIMEOUT 2
#define VK_STRUCTURE_TYPE_FENCE_CREATE_INFO 8
#define VK_NULL_HANDLE 0
#define VK_ERROR_DEVICE_LOST -4
typedef int VkResult;
typedef unsigned VkImage, VkFence;
typedef struct { int type; } VkFenceCreateInfo;
typedef void lsfg_chain;
typedef struct { int running, done, cancelled; } lsfg_graph_job;
typedef struct { unsigned width,height; } VkExtent2D;
static _Atomic int g_retirement_failed,g_state;
static unsigned waits,releases,clears,freed,created,fence_destroyed,submitted;
static VkResult idle_result;
static struct {
    int upward_measure,cold,cold_init,graph,auto_applied,mods,state,flow,output_init,rebuild_flow;
    struct { unsigned issued; } pacer;
    lsfg_graph_job rebuild_job,cold_job;
    void *rebuild_ready;
    VkFence rebuild_retire_fence;
    double rebuild_retire_at,rebuild_ready_at;
    VkExtent2D rebuild_extent;
    void *chain;VkExtent2D ext;
    unsigned out[LSFG_MAX_GENERATIONS],out_view[LSFG_MAX_GENERATIONS],out_mem[LSFG_MAX_GENERATIONS];
    struct { int pending; unsigned fence; } fr[NFG];
    uint64_t active_published_ns,count;unsigned warm_streak;double out_period,longer_since;
} F;
static pthread_mutex_t qmu=PTHREAD_MUTEX_INITIALIZER;
static struct { pthread_mutex_t *qmu;unsigned q,dev; } V={&qmu,1,1};
static VkResult create_fence(unsigned dev,const VkFenceCreateInfo *info,void *a,VkFence *f) {
    assert(dev&&info->type==VK_STRUCTURE_TYPE_FENCE_CREATE_INFO&&!a); *f=98; return VK_SUCCESS;
}
static void vkDestroyFence(unsigned dev,VkFence f,void *a) { assert(dev&&f==98&&!a); ++fence_destroyed; }
static VkResult submit(unsigned q,unsigned n,const void *si,VkFence fence) {
    assert(q&&!n&&!si&&fence==98); assert(pthread_mutex_trylock(&qmu)!=0); ++submitted; return VK_SUCCESS;
}
static VkResult wait(unsigned dev,VkFence f,int required) {
    assert(dev && (f==98 || (!required && f==99)));
    assert(!pthread_mutex_trylock(&qmu)); pthread_mutex_unlock(&qmu);
    ++waits; return idle_result;
}
static VkResult vk_wait_one_fence(VkResult (*proc)(unsigned,VkFence,int),unsigned dev,VkFence f,int required) {
    return proc(dev,f,required);
}
static void destroy(unsigned dev,unsigned obj,void *p) { assert(dev&&obj&&!p);++freed; }
static struct {
    VkResult (*vkCreateFence)(unsigned,const VkFenceCreateInfo*,void*,VkFence*);
    VkResult (*vkQueueSubmit)(unsigned,unsigned,const void*,VkFence);
    VkResult (*vkWaitForFences)(unsigned,VkFence,int);
    void (*vkDestroyImageView)(unsigned,unsigned,void*),(*vkDestroyImage)(unsigned,unsigned,void*),(*vkFreeMemory)(unsigned,unsigned,void*);
} vk={create_fence,submit,wait,destroy,destroy,destroy};
static void fg_timing_invalidate(void) {}
static void lsfg_graph_measure_drain(int *p) { (void)p; }
static void lsfg_graph_job_drain(lsfg_graph_job *job) { job->running=0; }
static void lsfg_graph_job_cancel(lsfg_graph_job *job) { job->cancelled=1; }
static int lsfg_graph_job_take(lsfg_graph_job *job,uint64_t epoch,lsfg_chain **out) {
    assert(epoch==1); if(!job->done)return 0;
    *out=job->cancelled?NULL:(void*)2; job->running=0; return 1;
}
static int lsfg_graph_job_start(lsfg_graph_job *job,const int *mods,VkExtent2D e,float flow,const unsigned *views,uint64_t cap,uint64_t epoch) {
    assert(mods&&e.width&&flow>0&&views[0]&&cap==UINT64_MAX&&epoch==1);
    *job=(lsfg_graph_job){.running=1};return 1;
}
static void vk_fg_fence_retired(unsigned f) { assert(f);++releases; }
static void lsfg_graph_owner_clear_idle(int *p) { (void)p;++clears; }
static void lsfg_chain_free(void *p) { if(p)++freed; }
static void lsfg_pacer_reset(void *p) { *(unsigned*)p=0; }
static void unavailable(const char *why,const char *arg) { (void)why;(void)arg;F.state=-1;atomic_store(&g_state,-1); }
static void log_text(const char *format, ...) { (void)format; }
#define VRED(...) log_text(__VA_ARGS__)
#define VLOG(...) ((void)0)
static int out_new(VkExtent2D e,int i,unsigned *view) { (void)e;++created;F.out[i]=30+i;*view=40+i;return 1; }
static double mono_s(void) { return 1.; }
'''+teardown+rebuild+r'''
static void setup(void) {
    memset(&F,0,sizeof F);F.chain=(void*)1;F.graph=1;F.cold=3;F.active_published_ns=42;
    F.out[0]=10;F.out_view[0]=11;F.out_mem[0]=12;F.fr[0].pending=1;F.fr[0].fence=99;
    waits=releases=clears=freed=created=fence_destroyed=submitted=0;atomic_store(&g_retirement_failed,0);atomic_store(&g_state,1);
}
int main(int argc,char **argv) {
    (void)argv;(void)unavailable;
    setup();idle_result=VK_ERROR_DEVICE_LOST;
    if(argc>1) {
        teardown();assert(waits==1&&submitted==1&&!fence_destroyed&&!releases&&!clears&&!freed&&F.chain==(void*)1&&F.out[0]==10);
        assert(F.out_view[0]==11&&F.out_mem[0]==12&&F.cold==3&&F.active_published_ns==42);
        assert(atomic_load(&g_retirement_failed)&&atomic_load(&g_state)==-1);
        return 0;
    }
    assert(rebuild((VkExtent2D){1920,1080},50)==-1);
    assert(!rebuild((VkExtent2D){1920,1080},50));
    assert(waits==1&&!releases&&!clears&&!freed&&!created&&F.chain==(void*)1&&F.out[0]==10);
    setup();idle_result=VK_SUCCESS;
    VkExtent2D extent={1920,1080};
    assert(rebuild(extent,50)==-1 && !F.rebuild_job.running && !waits);
    idle_result=VK_TIMEOUT;
    assert(rebuild(extent,50)==-1 && !F.rebuild_job.running && F.chain==(void*)1);
    idle_result=VK_SUCCESS;
    assert(rebuild(extent,50)==-1 && F.rebuild_job.running);
    assert(waits==2&&submitted==1&&fence_destroyed==1&&releases==1&&clears==1&&freed==4);
    assert(created==LSFG_MAX_GENERATIONS && !F.chain && F.output_init);
    F.rebuild_job.done=1;
    assert(rebuild(extent,50)==1 && F.chain==(void*)2 && F.cold_init);
    F.output_init=0;
    F.fr[0].pending=1;
    assert(rebuild(extent,60)==-1 && F.chain==(void*)2);
    F.rebuild_job.done=1; idle_result=VK_TIMEOUT;
    assert(rebuild(extent,60)==-1 && F.chain==(void*)2 && F.rebuild_ready==(void*)2);
    assert(!atomic_load(&g_retirement_failed));
    idle_result=VK_SUCCESS;
    assert(rebuild(extent,60)==1 && F.flow==60 && !F.rebuild_ready);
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
