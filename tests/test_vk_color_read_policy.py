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
 uint64_t keys[]={UINT64_C(0x3d63fd0962f02eb6),UINT64_C(0x1c3e5968474e37e6),
                  UINT64_C(0xc7929b0aa32a66c1),UINT64_C(0x0a56f005e457b9cc)};
 for(unsigned j=0;j<4;j++){
   unsigned slot=j==3?1:5, bit=1u<<slot;
   for(unsigned outputs=0;outputs<256;outputs++) for(unsigned m=0;m<16;m++){
     unsigned mask=m<<(slot*4);
     assert(vk_color_read_slots(keys[j],outputs,mask)==((outputs&bit)&&m?0:bit));
   }
 }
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
