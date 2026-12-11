"""Submission completion records reuse only retired CPU-owned storage."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
CORE=ROOT/'nxnative/dm/android/gfx_vk_core.c'

class CompletionRecords(unittest.TestCase):
    def test_real_completion_record_pool(self):
        s=CORE.read_text()
        start=s.index('enum { CPEND_INLINE_POST =')
        end=s.index('static cpend *g_ch, *g_ct;',start)
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <assert.h>
#define NSLOT 6
#define MAIN_CBS 32
#define PASSQ 512
typedef struct {uint64_t value;} post_op;
typedef struct {unsigned first,last;} vk_replay_span;
typedef struct {unsigned w,h,fmt,draws,fidx;} pass_meta;
static _Noreturn void die(const char *s) {(void)s;abort();}
static unsigned allocations,frees;
static void *count_malloc(size_t n) {++allocations;return malloc(n);}
static void count_free(void *p) {if(p)++frees;free(p);}
#define malloc count_malloc
#define free count_free
'''+s[start:end]+r'''
int main(void) {
    post_op ops[65];for(unsigned i=0;i<65;i++)ops[i].value=i+1;
    cpend *first=completion_record_acquire(0,ops,64);
    assert(first==&g_completion_slots[0] && first->n==64 && first->ops==first->inline_ops);
    assert(!allocations&&first->ops[63].value==64);
    first->fence=5;first->next=first;ops[0].value=99;
    cpend *overlap=completion_record_acquire(0,ops,65);
    assert(overlap!=first&&overlap->ops!=overlap->inline_ops&&allocations==2);
    assert(first->ops[0].value==1&&first->fence==5&&first->next==first);
    assert(overlap->ops[0].value==99&&overlap->ops[64].value==65);
    completion_post_ops_release(overlap);
    assert(atomic_load(&g_completion_busy[0])&&frees==1&&!overlap->ops&&!overlap->n);
    completion_post_ops_release(overlap); // idempotent; record still owned
    assert(frees==1&&overlap->rslot==0);
    completion_record_release(overlap);
    assert(atomic_load(&g_completion_busy[0])&&frees==2);
    completion_record_release(first);
    assert(!atomic_load(&g_completion_busy[0])&&frees==2);
    for(int i=0;i<10000;i++){
        cpend *c=completion_record_acquire(i%NSLOT,ops,1);
        assert(c==&g_completion_slots[i%NSLOT]&&c->ops[0].value==99&&!c->next);
        completion_record_release(c);
    }
    assert(allocations==2&&frees==2);
    cpend *c=completion_record_acquire(0,NULL,0);
    assert(!c->ops&&!c->n&&!c->next);completion_record_release(c);
    assert(allocations==2&&frees==2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_retirement_resets_only_command_buffers_touched_by_this_submission(self):
        source = CORE.read_text()
        start = source.index("static int completion_reset_commands(")
        end = source.index("\n}",start)+2
        fixture = r"""
#include <assert.h>
#include <stdint.h>
typedef unsigned VkCommandBuffer;
typedef int VkResult;
enum { VK_SUCCESS=0, VK_ERROR_DEVICE_LOST=-4 };
typedef struct {
    uint64_t fence;
    int nmain_alloc, nup_alloc, nmain_used, nup_used, up_used;
    VkCommandBuffer mains[4], ups[4];
} vksub_t;
typedef struct { uint64_t fence; int slot, rslot; } cpend;
static vksub_t g_slot[] = {{
    .fence = 5, .nmain_alloc = 4, .nup_alloc = 4,
    .mains = {1, 2, 3, 4}, .ups = {5, 6, 7, 8}
}};
static int g_prereset = 1;
static unsigned resets, seen, fail_cmd;
static int failure;
static void replay_fail(const char *source,VkResult result) { assert(source&&result!=VK_SUCCESS);failure=result; }
static int vkResetCommandBuffer(VkCommandBuffer cmd, unsigned flags) {
    assert(cmd >= 1 && cmd <= 8 && !flags);
    assert(!(seen & (1u << cmd)));
    resets++;
    seen |= 1u << cmd;
    return cmd==fail_cmd ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
""" + source[start:end] + r"""
static void retire(const cpend *c, unsigned expected, unsigned mask) {
    resets = seen = 0;
    assert(completion_reset_commands(c));
    assert(resets == expected && seen == mask);
}
int main(void) {
    cpend done = {.fence = 5, .slot = 0, .rslot = 0};
    vksub_t *s = &g_slot[0];
    s->nmain_used = s->nup_used = 1;
    retire(&done, 1, 1u << 1); // small submission after a burst
    s->nmain_used = 2;
    s->nup_used = 3;
    fail_cmd=2;resets=seen=0;
    assert(!completion_reset_commands(&done));
    assert(failure==VK_ERROR_DEVICE_LOST&&resets==2&&seen==6);
    fail_cmd=5;resets=seen=0;failure=0;
    assert(!completion_reset_commands(&done));
    assert(failure==VK_ERROR_DEVICE_LOST&&resets==3&&seen==0x26);
    fail_cmd=0;failure=0;
    retire(&done, 4, 0x66); // earlier split uploads, unused last upload slot
    s->up_used = 1;
    retire(&done, 5, 0xe6); // last upload was also recorded
    s->up_used = 0;
    done.slot = -1;
    retire(&done, 5, 0xe6); // failure may have left the last upload recording
    done.fence = 4;
    retire(&done, 0, 0);
    g_prereset = 0;
    done.fence = 5;
    retire(&done, 0, 0);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "reset.c"
            exe = src.with_suffix("")
            src.write_text(fixture)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=undefined", "-fno-sanitize-recover=all",
                            str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_production_retirement_order(self):
        s=CORE.read_text()
        main=s.split('static void *completion_main(void *a) {',1)[1].split('static void completion_start(void) {',1)[0]
        guest,retire=main.split('static void *completion_retire_main(void *a) {',1)
        self.assertNotIn('completion_record_release(c);',guest)
        self.assertNotIn('completion_reset_commands(c)',guest)
        self.assertNotIn('budget_read_retired(',guest)
        self.assertNotIn('vk_replay_work_complete(',guest)
        self.assertLess(retire.index('budget_read_retired('),retire.index('vk_replay_work_complete('))
        self.assertLess(retire.index('completion_reset_descriptors(c)'),retire.index('slot_publish_ready(c->fence)'))
        self.assertLess(retire.index('slot_publish_ready(c->fence)'),retire.index('vk_replay_work_complete('))
        self.assertLess(retire.index('vkGetQueryPoolResults('),retire.index('slot_publish_ready(c->fence)'))
        self.assertLess(retire.index('if (!completion_reset_commands(c)) break;'),retire.index('g_rh=c->next'))
        self.assertLess(retire.index('g_rh=c->next'),retire.index('completion_record_release(c);'))
        after=main.split('completion_record_release(c);',1)[1]
        self.assertNotIn('c->',after)
        self.assertIn('__atomic_store_n(&g_done, retired_fence, __ATOMIC_RELEASE)',after)
        submit=s.split('uint64_t mtl_sub_commit(void) {',1)[1]
        self.assertLess(submit.index('completion_record_acquire('),submit.index('vkQueueSubmit(V.q'))
        self.assertIn('REPLAY_SUBMIT_STALL frame=%llu source=%llu',submit)

    def test_copied_pool_state_is_owned_by_the_submission(self):
        s=CORE.read_text()
        recycle=s.split('static int slot_recycle(vksub_t *s, uint64_t *wait_end) {',1)[1].split('static vksub_t *cur',1)[0]
        self.assertIn('slot_requires_retirement(s) ? slot_wait_ready',recycle)
        begin=s.split('static void begin_segment(int continuing) {',1)[1].split('void mtl_sub_begin',1)[0]
        self.assertLess(begin.index('slot_recycle(s,'),begin.index('s->copied_pools ='))
        submit=s.split('uint64_t mtl_sub_commit(void) {',1)[1].split('uint64_t mtl_last_fence',1)[0]
        self.assertLess(submit.index('c->copied_pools = s->copied_pools;'),submit.index('completion_enqueue(c);'))
        worker=s.split('static void *completion_main(void *a) {',1)[1].split('static void completion_start',1)[0]
        self.assertIn('if (c->copied_pools) pools_copy_back(&g_slot[c->rslot]);',worker)
        self.assertLess(worker.index('pools_copy_back('),worker.index('__atomic_store_n(&g_done'))
