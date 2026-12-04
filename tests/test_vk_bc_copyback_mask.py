"""Skip BC copy-back only for attachments proven unchanged."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
class BcCopybackMask(unittest.TestCase):
    def test_all_masks_and_uncertain_writes(self):
        s=(ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start=s.find('static unsigned bc_copyback_mask(')
        helper=s[start:s.index('\n}',start)+2] if start>=0 else 'static unsigned bc_copyback_mask(unsigned written){return written;}'
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
enum {VK_ATTACHMENT_LOAD_OP_LOAD=0,VK_ATTACHMENT_LOAD_OP_CLEAR=1,VK_ATTACHMENT_LOAD_OP_DONT_CARE=2,VK_ATTACHMENT_STORE_OP_STORE=0,VK_ATTACHMENT_STORE_OP_DONT_CARE=1};
static unsigned P_color_cleared,P_color_drawn;
static int g_pass_wmem;
static struct {int loadOp,storeOp;} P_ca[8];
'''+helper+r'''
int main(void) {
 P_color_cleared=0x04; P_color_drawn=0x20;
 assert(bc_copyback_mask(255)==0x24);
 P_ca[1].loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
 P_ca[3].storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
 P_ca[6].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
 assert(bc_copyback_mask(255)==0x6e);
 g_pass_wmem=1;assert(bc_copyback_mask(255)==255);g_pass_wmem=0;
 assert(bc_copyback_mask(4)==4);assert(bc_copyback_mask(0)==0);
 for(unsigned m=0;m<256;m++){
  P_color_cleared=m;P_color_drawn=0;
  for(int i=0;i<8;i++){P_ca[i].loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;P_ca[i].storeOp=VK_ATTACHMENT_STORE_OP_STORE;}
  for(unsigned written=0;written<256;written++)assert(bc_copyback_mask(written)==(m&written));
 }
 puts("65536 exact mask combinations, uncertain attachment ops and shader write fallback PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        self.assertIn('bc_draw_back(bc_copyback_mask(written));',s)
