"""Captured BOTW attachment feedback: only omit stores of unwritten slots."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class ColorReadPolicy(unittest.TestCase):
    def test_policy(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_color_read_policy.h"
int main(void) {
 uint64_t fs=UINT64_C(0x2b8863c5e8ac8c3a);
 assert(vk_color_read_slots(fs,0,0xffffffffu)==129);
 assert(vk_color_read_slots(fs,1,0xffffffffu)==128);
 assert(vk_color_read_slots(fs,128,0xffffffffu)==1);
 assert(vk_color_read_slots(fs,129,0xffffffffu)==0);
 assert(vk_color_read_slots(fs,129,0x0000000fu)==128);
 assert(vk_color_read_slots(fs,129,0xf0000000u)==1);
 assert(vk_color_read_slots(0,0,0)==0);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
    def test_lifetime_contract(self):
        s=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('color_read_only_slots()',s)
        self.assertIn('color_store_none_slots()!=color_ro',s)
        self.assertIn('P_ca[c->index].storeOp == VK_ATTACHMENT_STORE_OP_NONE',s)
        self.assertIn('if (P_ca[i].loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD',s)
