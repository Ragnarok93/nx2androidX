"""Check the actual retained-pool admission path with deterministic fences."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PoolReuseEviction(unittest.TestCase):
    def test_single_compatible_eviction_and_pressure(self):
        src = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = src.index('static int zcf_put(')
        end = src.index('\n}', start) + 2
        harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
typedef int AHardwareBuffer, VkBuffer, VkDeviceMemory;
typedef struct {AHardwareBuffer *ahb; VkBuffer buf; VkDeviceMemory mem; uint64_t size,fence;} zcfree_t;
enum {ZCF_N=4};
static zcfree_t g_zcf[ZCF_N];
static int g_nzcf;
static uint64_t g_zcf_bytes,g_zcf_kept;
static pthread_mutex_t g_zcf_mu=PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_zcf_budget=100;
static uint64_t done=20;
static unsigned freed;
static int zcf_on(void){return 1;}
static uint64_t mtl_last_fence(void){return 21;}
static uint64_t vk_fence_done(void){return done;}
static void zcf_free_now(const zcfree_t *e){assert(e->fence<=done);++freed;}
''' + src[start:end] + r'''
int main(void){
    // More than one idle item would be required to make room. Leave
    // these in cache and defer the new buffer through its caller.
    g_nzcf=4;g_zcf_bytes=96;
    g_zcf[0]=(zcfree_t){0,1,0,8,12};
    g_zcf[1]=(zcfree_t){0,2,0,8,10};
    g_zcf[2]=(zcfree_t){0,3,0,60,25}; // busy
    g_zcf[3]=(zcfree_t){0,4,0,20,13};
    assert(!zcf_put(0,5,0,25)&&!freed&&g_zcf_bytes==96&&g_nzcf==4);
    // A single eligible victim can make room; pending items remain.
    assert(zcf_put(0,6,0,24)&&freed==1&&g_zcf_bytes==100&&g_nzcf==4);
    assert(g_zcf[2].buf==3&&g_zcf[3].buf==6&&g_zcf[3].fence==22);
    atomic_store(&g_zcf_budget,0);
    assert(!zcf_put(0,7,0,8)&&freed==1&&g_zcf_bytes==100);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            case = Path(directory) / 'reuse.c'
            case.write_text(harness)
            executable = case.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                            str(case), '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)
