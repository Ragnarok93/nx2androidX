"""Guest-visible completion is independent of backend resource retirement."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
CORE=ROOT/'nxnative/dm/android/gfx_vk_core.c'

class GuestCompletion(unittest.TestCase):
    def test_guest_wait_does_not_wait_for_slot_recycling(self):
        source=CORE.read_text()
        start=source.index('static void guest_completion_publish(')
        publish=source[start:source.index('\n}',start)+2]
        start=source.index('static uint64_t guest_memory_done(')
        snapshot=source[start:source.index('\n}',start)+2]
        start=source.index('int vk_gpu_pending(')
        pending=source[start:source.index('\n}',start)+2]
        start=source.index('int mtl_wait_guest(uint64_t fence, uint64_t timeout_ns) {')
        waits=source[start:source.index('\nvoid mtl_finish',start)]
        code=r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <time.h>
static pthread_mutex_t g_done_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_done_cv, g_guest_done_cv;
static uint64_t g_done, g_guest_done;
static unsigned g_done_waiters,g_guest_waiters;
static _Atomic int failure;
static int vk_replay_failure(void) { return atomic_load(&failure); }
static int guest_bytes;
static struct { uint64_t lo,hi,fence; } g_gw[]={{100,104,1},{104,108,2}};
static size_t g_ngw=2;
static uint64_t g_infl_racy_fence;
static int pool_cpu_view_racy(uint64_t a,uint64_t n) { (void)a; (void)n; return 0; }
static int infl_racy_overlaps(uint64_t a,uint64_t n,uint64_t done) {
    (void)a; (void)n; return g_infl_racy_fence>done;
}
'''+publish+'\n'+waits+'\n'+snapshot+'\n'+pending+r'''
static void *work(void *unused) {
    (void)unused;
    guest_bytes=42;
    guest_completion_publish(1);
    return NULL;
}
int main(void) {
    pthread_condattr_t attr;
    assert(!pthread_condattr_init(&attr));
    assert(!pthread_condattr_setclock(&attr,CLOCK_MONOTONIC));
    assert(!pthread_cond_init(&g_done_cv,&attr));
    assert(!pthread_cond_init(&g_guest_done_cv,&attr));
    pthread_condattr_destroy(&attr);
    assert(!mtl_wait_guest(1,0));
    assert(vk_gpu_pending(100,4) && vk_gpu_pending(104,4));
    assert(!vk_gpu_pending(101,0)&&!vk_gpu_pending(108,1));
    assert(vk_gpu_pending(UINT64_MAX-1,4));
    pthread_t worker;
    assert(!pthread_create(&worker,NULL,work,NULL));
    assert(mtl_wait_guest(1,1000000000));
    assert(guest_bytes==42);
    assert(!mtl_wait(1,0));
    assert(!vk_gpu_pending(100,4) && vk_gpu_pending(104,4));
    assert(!pthread_join(worker,NULL));
    guest_completion_publish(0);
    assert(mtl_wait_guest(1,0));
    assert(!mtl_wait_guest(2,1000000));
    assert(!g_guest_waiters&&!g_done_waiters);
    pthread_mutex_lock(&g_done_mu);
    __atomic_store_n(&g_done,1,__ATOMIC_RELEASE);
    pthread_cond_broadcast(&g_done_cv);
    pthread_mutex_unlock(&g_done_mu);
    assert(mtl_wait(1,0));
    atomic_store(&failure,1);
    assert(mtl_wait_guest(1,0));
    assert(!mtl_wait_guest(2,UINT64_MAX));
    assert(!mtl_wait(2,UINT64_MAX));
    g_ngw=0;assert(vk_gpu_pending(UINT64_MAX,1)&&!vk_gpu_pending(UINT64_MAX,0));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c'; p.write_text(code); exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',
                            '-fsanitize=undefined','-fno-sanitize-recover=all',
                            str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_publication_follows_copyback_and_counters_but_precedes_host_retirement(self):
        s=CORE.read_text().split('static void *completion_main(void *a) {',1)[1].split('static void completion_start',1)[0]
        point=s.index('guest_completion_publish(c->fence);',s.index('if (!event_only) {'))
        early=s.index('guest_completion_publish(c->fence);')
        self.assertLess(s.index('*o->val+=o->v'),early)
        self.assertLess(s.index('pools_copy_back('),early)
        self.assertLess(early,s.index('frame_read_retired('))
        self.assertLess(point,s.index('completion_transfer(c);'))
        self.assertLess(s.index('completion_transfer(c);'),s.index('vk_frame_timing_add('))
        self.assertLess(s.index('pools_copy_back('),point)
        self.assertLess(s.index('memcpy((void *)(uintptr_t)o->addr'),point)
        self.assertLess(point,s.index('completion_transfer(c);'))
        self.assertLess(s.index('completion_transfer(c);'),s.index('budget_read_retired('))
        self.assertLess(s.index('completion_transfer(c);'),s.index('completion_reset_commands(c)'))
        self.assertLess(point,s.index('__atomic_store_n(&g_done'))

    def test_no_post_ops_publish_before_driver_query_and_all_timing_is_after_publication(self):
        source=CORE.read_text()
        start=source.index('        if (c->copied_pools) pools_copy_back(&g_slot[c->rslot]);',source.index('static void *completion_main'))
        body=source[start:source.index('        // Replay workload timestamps',start)]
        h=source.index('static int frame_read_retired(')
        helper=source[h:source.index('\n}',h)+2]
        r=source.index('        if (c->frame_timing_deferred) {',source.index('static void *completion_retire_main(void *a) {'))
        retire=source[r:source.index('        uint64_t replay_ns=0;',r)]
        r=source.index('        if (c->frame_timed) {',r)
        retire+=source[r:source.index('        vk_replay_work_complete(',r)]
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "gfx_vk_replay_spans.h"
enum {CQ=8,VK_SUCCESS=0,VK_QUERY_RESULT_64_BIT=1,DM_GAME_RENDER_COND=0,NVN_COUNTER_TYPE_SAMPLES_PASSED=3};
typedef struct {int kind,mode,q,type;uint32_t *val,v;uintptr_t addr;} post_op;
typedef struct {int copied_pools,rslot,slot,n;uint64_t fence,frame,frame_ns;int frame_timed,frame_timing_deferred;post_op ops[2];} cpend;
typedef struct {uint64_t ticks,ready;} counter_query_result;
static struct {int dev;unsigned timestamp_bits;struct {struct {double timestampPeriod;} limits;} props;} V={1,64,{{625}}};
static int g_slot[1],g_tsq=1,g_frame_timing;
static uint64_t g_gpu_ns,guest_done,record[2];
static uint32_t event;
static int copied,published,queries,aggregations,expected_posts,failed_query,batches;
static uint64_t query_stamp[2]={10,20};
static void pools_copy_back(int *s){assert(s==g_slot&&!published);copied=1;}
static void guest_completion_publish(uint64_t fence){assert(copied&&!published);if(expected_posts==1){assert(event==42&&record[0]==1000&&record[1]==1000);}if(expected_posts==2)assert(event==45);guest_done=fence;published++;}
static int vkGetQueryPoolResults(int dev,int pool,uint32_t first,uint32_t count,size_t size,void *data,uint64_t stride,unsigned flags){
    assert(dev==1&&pool==1&&!first&&count==2&&size==16&&stride==8&&flags==1&&copied);
    assert(published==(expected_posts!=1));queries++;
    if(failed_query)return 1;
    memcpy(data,query_stamp,sizeof query_stamp);return 0;
}
static void vk_frame_timing_add(int *p,uint64_t frame,uint64_t ns){assert(p==&g_frame_timing&&frame==5&&ns==6250&&published);aggregations++;}
static uint64_t gpu_ticks(void){return 1000;}
static int counter_read_retired(cpend *c,int valid,counter_query_result *rows){assert(c->n&&!published);(void)valid;(void)rows;batches++;return 0;}
static int counter_retired_age(cpend *c,int q,uint64_t tend,int valid,counter_query_result *rows,int batch,uint64_t *age){(void)c;(void)q;(void)tend;(void)valid;(void)rows;(void)batch;(void)age;return 0;}
'''+helper+r'''
static void run(cpend *c){
'''+body+r'''
}
static void retire(cpend *c){
'''+retire+r'''
}
int main(void){
    cpend c={.copied_pools=1,.fence=1,.frame=5};
    run(&c);assert(published==1&&!queries&&!aggregations&&guest_done==1&&!batches);
    retire(&c);assert(queries==1&&aggregations==1);
    copied=published=0;expected_posts=1;c.n=2;c.fence=2;
    c.ops[0]=(post_op){.kind=1,.val=&event,.v=42};
    c.ops[1]=(post_op){.addr=(uintptr_t)record};
    run(&c);assert(published==1&&queries==2&&aggregations==1&&guest_done==2&&batches==1);
    retire(&c);assert(queries==2&&aggregations==2);
    copied=published=0;expected_posts=2;c.fence=3;
    c.ops[1]=(post_op){.kind=1,.mode=1,.val=&event,.v=3};
    run(&c);assert(published==1&&queries==2&&aggregations==2&&guest_done==3&&batches==1&&event==45);
    retire(&c);assert(queries==3&&aggregations==3);
    copied=published=expected_posts=0;failed_query=1;c.n=0;c.fence=4;
    run(&c);assert(published==1&&queries==3&&aggregations==3&&guest_done==4&&g_gpu_ns==18750&&batches==1);
    retire(&c);assert(queries==4&&aggregations==3);
    // Frame duration uses the same valid-bit arithmetic as replay budgets.
    uint64_t end,ns;failed_query=0;V.timestamp_bits=8;
    query_stamp[0]=250;query_stamp[1]=4;
    assert(frame_read_retired(&c,&end,&ns)&&end==4&&ns==6250);
    query_stamp[0]=4;query_stamp[1]=3;
    assert(!frame_read_retired(&c,&end,&ns));
    query_stamp[1]=4;assert(!frame_read_retired(&c,&end,&ns));
    query_stamp[1]=14;assert(frame_read_retired(&c,&end,&ns)&&ns==6250);
    V.timestamp_bits=0;assert(!frame_read_retired(&c,&end,&ns));
    V.timestamp_bits=64;V.props.limits.timestampPeriod=INFINITY;
    assert(!frame_read_retired(&c,&end,&ns));
    failed_query=1;assert(!frame_read_retired(&c,&end,&ns)&&!end&&!ns);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(CORE.parent),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
