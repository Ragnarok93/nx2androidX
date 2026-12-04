"""Native FIFO recovery requires persistent ready-but-late WSI feedback."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class NativeFifo(unittest.TestCase):
    def test_framegen_declaration_visible_before_fifo_gate(self):
        source = (ROOT/'nxnative/dm/android/gfx_vk_present.c').read_text()
        header = (ROOT/'nxnative/dm/android/dm_framegen.h').read_text()
        self.assertIn('int dm_fg_wants_input(void);', header)
        self.assertLess(source.index('#include "dm_framegen.h"'),
                        source.index('dm_fg_wants_input()'))

    def test_generated_and_real_share_opt_in_feedback(self):
        source = (ROOT/'nxnative/dm/android/gfx_vk_present.c').read_text()
        self.assertIn('if (out->source && out->desired_ns == pt[i].desiredPresentTime', source)
        self.assertIn('vk_native_fifo_candidate(radv_acquire, source_ticket, period)', source)
        self.assertNotIn('!dm_fg_wants_input() &&\n        !optional', source)

    def test_feedback_gate_and_lifecycle(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_native_fifo.h"
int main(void) {
    assert(vk_native_fifo_candidate(1,42,1./30.));
    assert(vk_native_fifo_candidate(1,42,1./40.));
    assert(vk_native_fifo_candidate(1,42,1./60.));
    assert(vk_native_fifo_candidate(1,42,1./120.));
    assert(!vk_native_fifo_candidate(0,42,1./60.));
    assert(!vk_native_fifo_candidate(1,0,1./60.));
    assert(!vk_native_fifo_candidate(1,42,-1));
    vk_native_fifo_guard g={0};
    uint64_t r=8333333,d=100000000,e=d+12500000;
    assert(!vk_native_fifo_feedback(&g,1,d,e,e,25000000,r));
    vk_native_fifo_mode(&g,1,100);
    assert(!vk_native_fifo_feedback(&g,99,d,e,e,25000000,r));
    for(unsigned i=100;i<115;++i) assert(!vk_native_fifo_feedback(&g,i,d,e,e,25000000,r));
    assert(!vk_native_fifo_feedback(&g,114,d,e,e,25000000,r));
    assert(vk_native_fifo_feedback(&g,115,d,e,e,25000000,r));
    assert(g.active);vk_native_fifo_mode(&g,1,116);assert(g.active);
    vk_native_fifo_mode(&g,0,116);assert(!g.active&&!g.count);
    vk_native_fifo_mode(&g,1,UINT32_MAX-7);
    for(unsigned i=0;i<16;++i) assert(!vk_native_fifo_feedback(&g,UINT32_MAX-7+i,d,e,e,0,r));
    assert(!g.active);
    for(unsigned i=0;i<15;++i) assert(!vk_native_fifo_feedback(&g,8+i,d,e,e+2*r,25000000,r));
    for(unsigned i=23;i<34;++i) assert(!vk_native_fifo_feedback(&g,i,d,e,e,25000000,r));
    assert(vk_native_fifo_feedback(&g,34,d,e,e,25000000,r));
    vk_native_fifo_mode(&g,0,35);
    vk_native_fifo_mode(&g,1,35);
    // Actual wrapped margins from the BOTW capture must not count as readiness.
    for(unsigned i=35;i<51;i++) assert(!vk_native_fifo_feedback(&g,i,d,e,e,
        i==50 ? UINT64_C(18446744073698736304) :
        i&1 ? UINT64_C(18446744073705655288) : UINT64_C(18446744073707802124),r));
    assert(!g.active&&!g.count&&!g.have_last&&!g.late_mask);
    // Malformed earliest/actual order cannot alter the evidence either.
    assert(!vk_native_fifo_feedback(&g,51,d,e,e-1,25000000,r));
    assert(!g.count&&!g.have_last);
    for(unsigned i=52;i<67;i++) assert(!vk_native_fifo_feedback(&g,i,d,e,e,25000000,r));
    assert(!vk_native_fifo_feedback(&g,67,d,e,e,UINT64_C(18446744073703088218),r));
    assert(g.count==15&&g.last==66&&!g.active);
    assert(vk_native_fifo_feedback(&g,68,d,e,e,25000000,r));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(code)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(ROOT/'nxnative/dm/android'),
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
