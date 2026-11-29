"""Check the actual retained-pool admission path with deterministic fences."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PoolReuseEviction(unittest.TestCase):
    def test_single_compatible_eviction_and_pressure(self):
        src = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        complete = src.index('static void zcf_destroy_retired(')
        complete_end = src.index('\n}', complete) + 2
        fence = src.index('static uint64_t pool_retire_fence(void) {')
        fence_end = src.index('\n}', fence) + 2
        self.assertIn('slab_give(p.slab, p.slot, pool_retire_fence())', src)
        start = src.index('static int zcf_take(')
        end = src.index('\n}', src.index('static void zcf_trim_to(')) + 2
        harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gfx_vk_pool_observation.h"
#include "gfx_vk_retire_queue.h"
#define VK_NULL_HANDLE 0
#define VKLOG(...) ((void)0)
typedef int AHardwareBuffer, VkBuffer, VkDeviceMemory;
typedef struct {AHardwareBuffer *ahb; VkBuffer buf; VkDeviceMemory mem; uint64_t size,fence,allocation_bytes;} zcfree_t;
typedef struct { zcfree_t entry; int charged; } zcf_retired;
enum {ZCF_N=4};
static zcfree_t g_zcf[ZCF_N];
static int g_nzcf;
static uint64_t g_zcf_bytes,g_zcf_kept,g_zcf_hit,g_zcf_miss,g_zcf_pending_bytes;
static int g_zcf_pending_count;
static vk_pool_reuse_observation g_zcf_observation;
static pthread_mutex_t g_zcf_mu=PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_zcf_budget=100;
static uint64_t done=20;
static unsigned freed,queued;
static zcfree_t waiting;
static int zcf_on(void){return 1;}
static pthread_mutex_t g_df_mu=PTHREAD_MUTEX_INITIALIZER;
static vk_retire_queue g_df;
static uint64_t vk_fence_done(void){return done;}
static void zcf_free_now(const zcfree_t *e){assert(e->fence<=done);++freed;}
static void zcf_defer_free(const zcfree_t *e,int charged){assert(charged&&e->fence<=done);assert(!pthread_mutex_trylock(&g_zcf_mu));pthread_mutex_unlock(&g_zcf_mu);waiting=*e;++queued;}
''' + src[fence:fence_end] + '\n' + src[complete:complete_end] + '\n' + src[start:end] + r'''
int main(void){
    // More than one idle item would be required to make room. Leave
    // these in cache and defer the new buffer through its caller.
    vk_retire_begin(&g_df,22);
    g_nzcf=4;g_zcf_bytes=96;
    g_zcf[0]=(zcfree_t){0,1,0,8,12,8};
    g_zcf[1]=(zcfree_t){0,2,0,8,10,8};
    g_zcf[2]=(zcfree_t){0,3,0,60,25,60}; // busy
    g_zcf[3]=(zcfree_t){0,4,0,20,13,20};
    assert(!zcf_put(0,5,0,25,25)&&!freed&&g_zcf_bytes==96&&g_nzcf==4);
    // A single eligible victim is queued, never destroyed by the producer.
    assert(!zcf_put(0,6,0,24,24)&&!freed&&queued==1&&waiting.buf==4);
    assert(g_zcf_bytes==76&&g_nzcf==3&&g_zcf_pending_bytes==20&&g_zcf_pending_count==1);
    assert(!zcf_put(0,7,0,24,24)&&queued==1); // no admission against pending bytes
    atomic_store(&g_zcf_budget,0);
    assert(!zcf_put(0,7,0,8,8)&&!freed&&g_zcf_bytes==76);
    atomic_store(&g_zcf_budget,100);
    zcf_retired *r=malloc(sizeof *r);assert(r);*r=(zcf_retired){waiting,1};
    zcf_destroy_retired(r);
    assert(!g_zcf_pending_bytes&&!g_zcf_pending_count&&freed==1);
    assert(zcf_put(0,6,0,24,24)&&g_zcf_bytes==100&&g_nzcf==4);
    assert(g_zcf[2].buf==3&&g_zcf[3].buf==6&&g_zcf[3].fence==22);
    assert(g_zcf_observation.capacity==3 && g_zcf_observation.admitted==1 &&
        g_zcf_observation.evicted==1 && g_zcf_observation.budget_zero==1);
    assert(!zcf_put(0,8,0,26,26) && g_zcf_observation.entry_limit==1);
    zcfree_t out;
    assert(!zcf_take(60,&out));
    assert(!zcf_take(61,&out));
    assert(zcf_take(8,&out));
    assert(g_zcf_observation.hit==1 && g_zcf_observation.fence_blocked==1 &&
        g_zcf_observation.size_miss==1);
    g_nzcf=0;g_zcf_bytes=0;
    assert(!zcf_take(8,&out) && g_zcf_observation.empty==1);
    assert(vk_pool_observe_class(256ull<<10)==0 && vk_pool_observe_class((256ull<<10)+1)==1);
    assert(vk_pool_observe_class(1ull<<20)==1 && vk_pool_observe_class((1ull<<20)+1)==2);
    assert(vk_pool_observe_class(4ull<<20)==2 && vk_pool_observe_class((4ull<<20)+1)==3);
    assert(vk_pool_observe_class(16ull<<20)==3 && vk_pool_observe_class((16ull<<20)+1)==4);
    assert(vk_pool_observe_class(UINT64_MAX)==4);
    // Idle after completed replay: immediately reusable, without a future submit.
    done=22;
    assert(zcf_put(0,9,0,8,8));
    assert(g_zcf[0].fence==22 && zcf_take(8,&out) && out.buf==9);
    // An open reservation must still block the exact same allocation.
    vk_retire_begin(&g_df,23);
    assert(zcf_put(0,10,0,8,8));
    assert(g_zcf[0].fence==23 && !zcf_take(8,&out));
    done=23;
    assert(zcf_take(8,&out) && out.buf==10);
    // Startup with no submitted work also requires no future submission.
    g_df=(vk_retire_queue){0};done=0;
    assert(zcf_put(0,11,0,8,8));
    assert(g_zcf[0].fence==0 && zcf_take(8,&out) && out.buf==11);
    // Pressure trim transfers completed entries and retains busy backing.
    g_nzcf=2;g_zcf_bytes=24;done=21;
    g_zcf[0]=(zcfree_t){0,1,0,8,20,8};
    g_zcf[1]=(zcfree_t){0,2,0,16,22,16};
    atomic_store(&g_zcf_budget,0);
    zcf_trim_to(0);
    assert(freed==1 && queued==2 && waiting.buf==1 && g_nzcf==1 && g_zcf_bytes==16);
    assert(g_zcf_pending_bytes==8 && g_zcf_pending_count==1);
    zcf_trim_to(0);assert(queued==2);
    r=malloc(sizeof *r);assert(r);*r=(zcf_retired){waiting,1};zcf_destroy_retired(r);
    assert(freed==2 && !g_zcf_pending_bytes && !g_zcf_pending_count);
    done=22;zcf_trim_to(0);
    assert(queued==3 && waiting.buf==2 && !g_nzcf && !g_zcf_bytes);
    assert(g_zcf_pending_bytes==16 && g_zcf_pending_count==1);
    r=malloc(sizeof *r);assert(r);*r=(zcf_retired){waiting,1};zcf_destroy_retired(r);
    assert(freed==3 && !g_zcf_pending_bytes && !g_zcf_pending_count);
    atomic_store(&g_zcf_budget,100);
    // Guest range length remains the lookup key, but the imported allocation
    // size is the budget charge and remains charged through destruction.
    assert(!zcf_put(0,12,0,8,26));
    assert(!zcf_put(0,12,0,8,0));
    assert(!zcf_put(0,12,0,8,7));
    assert(zcf_put(0,12,0,8,24)&&g_zcf_bytes==24);
    assert(!zcf_take(24,&out));
    assert(zcf_take(8,&out)&&out.allocation_bytes==24&&!g_zcf_bytes);
    assert(zcf_put(0,13,0,8,24));
    zcf_trim_to(0);
    assert(g_zcf_pending_bytes==24&&g_zcf_pending_count==1&&!g_zcf_bytes);
    r=malloc(sizeof *r);assert(r);*r=(zcf_retired){waiting,1};zcf_destroy_retired(r);
    assert(freed==4&&!g_zcf_pending_bytes&&!g_zcf_pending_count);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            case = Path(directory) / 'reuse.c'
            case.write_text(harness)
            executable = case.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-I', str(ROOT / 'nxnative/dm/android'), str(case), '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)
