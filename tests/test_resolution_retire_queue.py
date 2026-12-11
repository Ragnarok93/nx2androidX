"""Fence-owned resource retirement: FIFO ordering and no early free."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class RetireQueue(unittest.TestCase):
    def test_open_and_idle_fences(self):
        source = r'''
#include <assert.h>
#include "gfx_vk_retire_queue.h"
int main(void) {
    vk_retire_queue q = {0};
    vk_retire_entry view = {.kind=3}, buffer = {.kind=0}, next = {.kind=2};
    vk_retire_begin(&q, 7);
    vk_retire_push(&q, &view);
    // Submission 7 is open. Even a completed submission 6 cannot retire it.
    assert(vk_retire_pop(&q, 6) == NULL);
    // Closing is implicit: idle frees inherit the last submitted fence.
    vk_retire_push(&q, &buffer);
    vk_retire_begin(&q, 8);
    vk_retire_push(&q, &next);
    assert(vk_retire_pop(&q, 7) == &view);
    assert(vk_retire_pop(&q, 7) == &buffer);
    assert(vk_retire_pop(&q, 7) == NULL);
    assert(vk_retire_pop(&q, 8) == &next);
    assert(!q.head && !q.tail);
    vk_retire_push(&q, &view);
    assert(vk_retire_pop(&q, 8) == &view);
    assert(!q.head && !q.tail);
    vk_retire_queue initial = {0};
    vk_retire_push(&initial, &view);
    assert(vk_retire_pop(&initial, 0) == &view);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(source)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-I', str(ROOT / 'nxnative/dm/android'), str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_pool_allocation_stays_charged_until_driver_free(self):
        core = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()

        def extract(signature):
            start = core.index(signature)
            return core[start:core.index('\n}\n', start) + 3]

        source = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include "gfx_vk_retire_queue.h"

typedef void *VkBuffer, *VkImage, *VkDeviceMemory, *VkImageView, *VkBufferView, *VkPipeline;
typedef void vk_rs_variant;
typedef void zcf_retired;
static struct { void *dev; } V;
static pthread_mutex_t g_df_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_df_cv = PTHREAD_COND_INITIALIZER;
static vk_retire_queue g_df;
static _Atomic uint64_t g_pool_retiring_bytes;
static int calls,notifications;
static int count_signal(pthread_cond_t *cv){assert(cv==&g_df_cv);notifications++;return 0;}
#define pthread_cond_signal count_signal
static VkPipeline expected_pipeline;
static void die(const char *msg) { (void)msg; abort(); }
static void vkDestroyBuffer(void *dev, VkBuffer buffer, void *allocator) {
    (void)dev; (void)allocator;
    assert(buffer && calls++ == 0 && atomic_load(&g_pool_retiring_bytes) == 4096);
}
static void vkFreeMemory(void *dev, VkDeviceMemory memory, void *allocator) {
    (void)dev; (void)allocator;
    assert(memory && calls++ == 1 && atomic_load(&g_pool_retiring_bytes) == 4096);
}
static void vkDestroyPipeline(void *dev, VkPipeline pipeline, void *allocator) {
    assert(dev == V.dev && allocator == NULL);
    assert(pipeline && pipeline == expected_pipeline && calls++ == 2);
    assert(!atomic_load(&g_pool_retiring_bytes));
}
#define vkDestroyImage(...) abort()
#define vkDestroyImageView(...) abort()
#define vkDestroyBufferView(...) abort()
#define vk_rs_variant_destroy(...) abort()
#define zcf_destroy_retired(...) abort()
#define slab_destroy_retired(...) abort()
void img_sub_free_(void *storage) { (void)storage; abort(); }

ENQUEUE
DESTROY

int main(void) {
    vk_retire_begin(&g_df, 7);
    int buffer, memory, pipeline;
    df_add_charged(0, &buffer, &memory, 4096);
    assert(atomic_load(&g_pool_retiring_bytes) == 4096);
    vk_retire_begin(&g_df, 8);
    expected_pipeline = &pipeline;
    df_add_charged(7, &pipeline, NULL, 0);
    assert(notifications==1);
    assert(!vk_retire_pop(&g_df, 6));
    vk_retire_entry *entry = vk_retire_pop(&g_df, 7);
    assert(entry && atomic_load(&g_pool_retiring_bytes) == 4096);
    df_destroy(entry);
    assert(calls == 2 && !atomic_load(&g_pool_retiring_bytes));
    free(entry);
    assert(!vk_retire_pop(&g_df, 7));
    assert(calls == 2);
    entry = vk_retire_pop(&g_df, 8);
    assert(entry && entry->kind == 7 && entry->a == expected_pipeline);
    df_destroy(entry);
    assert(calls == 3 && !atomic_load(&g_pool_retiring_bytes));
    free(entry);
    assert(!g_df.head && !g_df.tail);
    return 0;
}
'''.replace('ENQUEUE', extract('static void df_add_charged(')).replace(
            'DESTROY', extract('static void df_destroy('))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'case.c'
            path.write_text(source)
            exe = path.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                '-I', str(ROOT / 'nxnative/dm/android'), str(path), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
