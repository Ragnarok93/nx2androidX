"""Refresh actual dependency retirement at output submission, not before the queue lock."""
from pathlib import Path
import subprocess, tempfile, unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / 'nxnative/dm/android'

class DependencyRetirement(unittest.TestCase):
    def test_submission_boundary_and_reused_fence(self):
        present = (ANDROID/'gfx_vk_present.c').read_text()
        core = (ANDROID/'gfx_vk_core.c').read_text()
        self.assertIn('vk_gpu_execution_done()',present)
        worker=core.split('static void *completion_main(void *a) {',1)[1].split('static void *completion_retire_main',1)[0]
        self.assertLess(worker.index('gpu_execution_probe(c->fence,tail,&probe_after)'),worker.index('if (!wait_fence(c->fence)) break;'))
        self.assertLess(worker.index('if (!wait_fence(c->fence)) break;'),worker.index('pools_copy_back('))
        self.assertLess(worker.index('gpu_execution_publish(c->fence)'),worker.index('pools_copy_back('))
        start = present.index('static uint64_t pace_dependencies_remaining(')
        end = present.index('static void present_acquire_rejected', start)
        # Extract only the function under test; diagnostics may follow it.
        helper_start = present.rfind('static int present_dependency_ready(', 0, start)
        helper = present[helper_start:present.index('\n}', helper_start)+2] + '\n' + present[start:present.index('\n}', start)+2]
        start = present.index('    uint64_t remaining_ns =', end)
        end = present.index('    const unsigned path', start)
        before = present[start:end]
        start = present.index('    uint64_t stall_submit = mono_ns();', end)
        end = present.index('    if (vivid)', start)
        after = present[start:end]
        code = r'''
#include <assert.h>
#include "gfx_vk_pace_policy.h"
typedef unsigned VkFence;
typedef struct { uint64_t last_serial,recent_ns; unsigned pending,submits; } vk_replay_dependency;
static struct { int dev,has_dtiming; } V={0,1};
static int g_pace_on=1, fifo_recovery, committed, flexible;
static uint64_t g_refresh_ns=10000000,done;
static VkFence g_pace_last_fence,g_pfence[]={3,1,2};
static unsigned g_present_fence_ready;
static unsigned ready,locked,reads,polls;
static vk_replay_dependency row;
#define VK_TRUE 1
#define VK_SUCCESS 0
static int vkWaitForFences(int dev,unsigned count,const VkFence *f,int all,uint64_t timeout) {
    (void)dev;assert(count==1 && all && !timeout);
    ++polls;return !(ready&(1u<<*f));
}
static uint64_t vk_gpu_execution_done(void) { return done; }
static vk_replay_dependency vk_replay_source_dependency(uint64_t ticket) {
    assert(ticket==42 && !locked);++reads;return row;
}
static uint64_t mono_ns(void) { return 1; }
static int g_pres_cost;
static int dm_present_gpu_submit(int *p,unsigned k) { (void)p;(void)k;return 0; }
static vk_pace_cost_key g_compose_slot_key[1];
static unsigned g_compose_slot_id[1],g_pace_id;
'''+helper+r'''
static uint64_t output(VkFence source_dependency,VkFence previous,
                       unsigned final_ready,uint64_t final_done,double period) {
    uint64_t source_ticket=42;
    unsigned k=0;
    int measure_cost=0;
    vk_pace_cost_key compose_key={0};
    g_pace_last_fence=previous;
    done=0;ready=0;reads=polls=locked=0;
'''+before+r'''
    // Queue lock and submit boundary. Old slot 3 was waited successfully
    // before reset; after submission it now denotes the NEW output.
    locked=1;ready=final_ready;done=final_done;
'''+after+r'''
    (void)stall_submit;
    assert(g_pace_last_fence==3);
    return remaining_ns;
}
int main(void) {
    row=(vk_replay_dependency){.last_serial=10,.recent_ns=8000000,.pending=2,.submits=2};
    assert(output(0,2,1u<<2,10,.025)==0); // retired replay + prior output
    assert(reads==1 && polls==1);
    // A previously observed presentation-fence completion survives until reset.
    g_present_fence_ready=1u<<2;
    assert(output(0,2,0,10,.025)==0 && !polls);
    g_present_fence_ready=0;
    assert(output(1,2,(1u<<1)|(1u<<2),0,.025)==0); // retired source chain proves readiness
    assert(g_present_fence_ready==((1u<<1)|(1u<<2)));
    g_present_fence_ready=0;
    assert(output(4,0,1u<<4,0,.025)==0 && polls==1 && !g_present_fence_ready);
    assert(output(3,3,0,0,.025)==0); // do not query the newly reset output fence
    assert(!polls);
    assert(output(1,3,0,10,.025)==2500000); // actual chain still pending
    assert(output(0,2,0,0,.025)==10500000); // genuinely outstanding work
    row=(vk_replay_dependency){0};
    assert(output(0,0,0,100,.025)==5000000); // unknown source is not proof
    assert(output(1,2,0,0,-1)==0 && !reads && !polls); // redraw
    // FIFO recovery does not need an explicit presentation dependency
    // estimate. It still publishes the submitted output fence.
    fifo_recovery=1;
    assert(output(1,2,0,0,1./60.)==0 && !reads && !polls);
    fifo_recovery=0;
    committed=1;
    assert(output(1,2,0,0,.025)==0 && !reads && !polls);
    committed=0;flexible=1;
    assert(output(1,2,0,0,.025)==0 && !reads && !polls);
    flexible=0;
    assert(output(1,2,0,0,.025)>0 && reads && polls);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c';src.write_text(code);exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                '-I',str(ANDROID),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
