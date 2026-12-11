"""Exercise replay configuration epochs and non-retirement on a failed fence."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative/dm/android"


class ReplayConfigAndFences(unittest.TestCase):
    @unittest.skipUnless(sys.platform.startswith("linux"), "requires monotonic pthread conditions")
    def test_refresh_deadline_and_failed_fence(self):
        core = (ANDROID / "gfx_vk_core.c").read_text()
        latch = core[core.index("static _Atomic int g_replay_failure;"):
                     core.index("static int wait_fence(uint64_t f) {")]
        start = core.index("static void replay_wake_workers(void) {")
        wake = core[start:core.index("\n}", start)+2]
        start = core.index("int mtl_wait(uint64_t fence, uint64_t timeout_ns) {")
        waiter = core[start:core.index("\nvoid mtl_finish", start)]
        start = core.index("static int completion_wait_init(void) {")
        init = core[start:core.index("\n}", start)+2]
        fixture = r"""
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>
#include <vulkan/vulkan_core.h>
#include "gfx_vk_replay_config.h"
#include "gfx_vk_fence_wait.h"
static pthread_mutex_t g_done_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_done_cv, g_guest_done_cv, g_slot_ready_cv;
static pthread_mutex_t g_cmu=PTHREAD_MUTEX_INITIALIZER,g_df_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ccv=PTHREAD_COND_INITIALIZER,g_rcv=PTHREAD_COND_INITIALIZER,g_df_cv=PTHREAD_COND_INITIALIZER;
static uint64_t g_done;
static unsigned logs,g_done_waiters;
#define VKLOG(...) ((void)++logs)
""" + init + latch + wake + waiter + r"""
static uint64_t timeout;
static VkResult VKAPI_CALL wait_stub(VkDevice device, uint32_t n, const VkFence *fences,
                                     VkBool32 all, uint64_t ns) {
    assert(device && n==1 && fences[0] && all);
    timeout=ns;
    return VK_TIMEOUT;
}
static void *slot_failure_wait(void *unused) {
    (void)unused;
    pthread_mutex_lock(&g_done_mu);
    while (!vk_replay_failure()) assert(!pthread_cond_wait(&g_slot_ready_cv,&g_done_mu));
    pthread_mutex_unlock(&g_done_mu);
    return NULL;
}
static void *thread_wait(void *unused) {
    (void)unused;
    assert(!mtl_wait(2, UINT64_MAX));
    return NULL;
}
int main(void) {
    vk_replay_config_refresh refresh={0};
    assert(vk_replay_config_needs_refresh(&refresh,0));
    for(unsigned i=0;i<63;i++)assert(!vk_replay_config_needs_refresh(&refresh,0));
    assert(vk_replay_config_needs_refresh(&refresh,0));
    assert(vk_replay_config_needs_refresh(&refresh,1));
    assert(!vk_replay_config_needs_refresh(&refresh,1));
    VkDevice dev=(VkDevice)(uintptr_t)1;
    VkFence fence=(VkFence)(uintptr_t)2;
    assert(vk_wait_one_fence(wait_stub,dev,fence,0)==VK_TIMEOUT && timeout==0);
    assert(!vk_replay_failure());
    VkResult result=vk_wait_one_fence(wait_stub,dev,fence,1);
    assert(result==VK_TIMEOUT && timeout==UINT64_C(2000000000));
    assert(!completion_wait_init());
    g_done=1;
    struct timespec before, after;
    assert(!clock_gettime(CLOCK_MONOTONIC,&before));
    assert(!mtl_wait(2,20000000));
    assert(!clock_gettime(CLOCK_MONOTONIC,&after));
    int64_t elapsed=(after.tv_sec-before.tv_sec)*INT64_C(1000000000)+after.tv_nsec-before.tv_nsec;
    assert(elapsed>=15000000&&!g_done_waiters);
    pthread_t worker,slot_worker;
    assert(!pthread_create(&worker,NULL,thread_wait,NULL));
    assert(!pthread_create(&slot_worker,NULL,slot_failure_wait,NULL));
    // Wait until the full-retirement waiter has registered, so the failure
    // broadcast actually exercises the new counted-waiter path.
    for (;;) {
        pthread_mutex_lock(&g_done_mu);unsigned waiting=g_done_waiters;pthread_mutex_unlock(&g_done_mu);
        if(waiting)break;
        const struct timespec delay={0,1000000};nanosleep(&delay,NULL);
    }
    replay_fail("frame ring",result);
    assert(!pthread_join(worker,NULL));
    assert(!pthread_join(slot_worker,NULL));
    assert(g_done==1 && mtl_wait(1,0) && !mtl_wait(2,0) && !g_done_waiters);
    assert(vk_replay_failure()==VK_TIMEOUT && logs==1);
    replay_fail("second cause",VK_ERROR_DEVICE_LOST);
    assert(vk_replay_failure()==VK_TIMEOUT && logs==1);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "failure.c"
            exe = src.with_suffix("")
            src.write_text(fixture)
            includes = ROOT / "nxnative/dm/third_party/vulkan-headers/include"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-parameter", "-pthread", "-I", str(includes),
                            "-I", str(ANDROID), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
