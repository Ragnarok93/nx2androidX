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

    def test_production_retirement_order(self):
        s=CORE.read_text()
        main=s.split('static void *completion_main(void *a) {',1)[1].split('static void completion_start(void) {',1)[0]
        self.assertLess(main.index('g_ch = c->next'),main.index('completion_record_release(c);'))
        self.assertLess(main.index('vkResetCommandBuffer'),main.index('completion_record_release(c);'))
        after=main.split('completion_record_release(c);',1)[1]
        self.assertNotIn('c->',after)
        self.assertIn('__atomic_store_n(&g_done, retired_fence, __ATOMIC_RELEASE)',after)
        submit=s.split('uint64_t mtl_sub_commit(void) {',1)[1]
        self.assertLess(submit.index('completion_record_acquire('),submit.index('vkQueueSubmit(V.q'))
        self.assertIn('REPLAY_SUBMIT_STALL frame=%llu source=%llu',submit)

    def test_copied_pool_state_is_owned_by_the_submission(self):
        s=CORE.read_text()
        recycle=s.split('static int slot_recycle(vksub_t *s, uint64_t *wait_end) {',1)[1].split('static vksub_t *cur',1)[0]
        self.assertIn('g_prereset || g_budget_q || s->copied_pools ? mtl_wait',recycle)
        begin=s.split('static void begin_segment(int continuing) {',1)[1].split('void mtl_sub_begin',1)[0]
        self.assertLess(begin.index('slot_recycle(s,'),begin.index('s->copied_pools ='))
        submit=s.split('uint64_t mtl_sub_commit(void) {',1)[1].split('uint64_t mtl_last_fence',1)[0]
        self.assertLess(submit.index('c->copied_pools = s->copied_pools;'),submit.index('g_ct->next = c'))
        worker=s.split('static void *completion_main(void *a) {',1)[1].split('static void completion_start',1)[0]
        self.assertIn('if (c->copied_pools) pools_copy_back(&g_slot[c->rslot]);',worker)
        self.assertLess(worker.index('pools_copy_back('),worker.index('__atomic_store_n(&g_done'))
