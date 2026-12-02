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

    def test_feedback_gate_and_lifecycle(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_native_fifo.h"
int main(void) {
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
