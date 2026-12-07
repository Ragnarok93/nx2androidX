"""Mapped scratch bounds and completion-query reuse regressions."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
CORE=ROOT/'nxnative/dm/android/gfx_vk_core.c'

class ScratchBounds(unittest.TestCase):
    def test_real_arithmetic(self):
        s=CORE.read_text()
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
typedef uint64_t VkDeviceSize;
'''+s[s.index('static int scratch_span('):s.index('void *vk_scratch(')]+r'''
int main(void) {
    uint64_t o=0;
    assert(scratch_span(1,64,48,16,&o)&&o==16);
    assert(!scratch_span(1,64,49,16,&o));
    assert(!scratch_span(UINT64_MAX-1,UINT64_MAX,1,16,&o));
    assert(!scratch_span(0,64,UINT64_MAX,16,&o));
    assert(!scratch_span(65,64,0,1,&o));
    assert(!scratch_span(1,64,1,0,&o));
    assert(!scratch_span(1,64,1,3,&o));
    assert(scratch_span(64,64,0,16,&o)&&o==64);
    assert(scratch_size(1,8ull<<20,&o)&&o==(8ull<<20));
    assert(scratch_size((8ull<<20)+1,8ull<<20,&o)&&o==(8ull<<20)+65536);
    assert(!scratch_size(UINT64_MAX,8ull<<20,&o));
    assert(!scratch_size(1,0,&o));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_production_scratch_and_post_guard(self):
        s=CORE.read_text()
        scratch=s.split('void *vk_scratch(',1)[1].split('// Deferred GPU object',1)[0]
        self.assertIn('scratch_span(b->used,b->size,n,align,&o)',scratch)
        self.assertIn('scratch_size(n,blk,&block_size)',scratch)
        self.assertLess(scratch.index('if (!next) die('),scratch.index('s->blk=next'))
        post=s.split('static void post(post_op o)',1)[1].split('void mtl_init(',1)[0]
        self.assertLess(post.index('if (!next) die('),post.index('s->post=next'))

    def test_completed_pair_read_once_for_two_consumers(self):
        s=CORE.read_text().split('static void *completion_main(void *a) {',1)[1].split('static void completion_start(void) {',1)[0]
        self.assertEqual(s.count('vkGetQueryPoolResults(V.dev,g_tsq,'),1)
        self.assertNotIn('vkGetQueryPoolResults(V.dev, g_tsq,',s)
        self.assertIn('tend=t[1];',s)
        self.assertIn('vk_frame_timing_add(&g_frame_timing,c->frame,frame_ns);',s)
        self.assertLess(s.index('if (!event_only) guest_completion_publish(c->fence);'),s.index('vk_frame_timing_add(&g_frame_timing,c->frame,frame_ns);'))
        self.assertIn('if (tend) {',s)
        self.assertLess(s.index('tend=t[1];'),s.index('uint64_t now = gpu_ticks();'))
