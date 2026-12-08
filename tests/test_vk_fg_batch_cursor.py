"""Pre-generation slot selection must preserve an ordered real-output reservation."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class FgBatchCursor(unittest.TestCase):
    def test_ready_mask_exhaustive(self):
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_present_slot.h"
static unsigned prefix(uint32_t cur,unsigned mask){unsigned n=0;while(n<4&&(mask&(1u<<((cur+n)%8))))n++;return n;}
int main(void){
 unsigned checks=0;
 for(unsigned m=0;m<256;m++)for(unsigned off=0;off<16;off++){
  uint32_t cur=UINT32_MAX-7+off,expected=cur;
  unsigned best=prefix(cur,m);
  for(unsigned i=1;i<8;i++){unsigned n=prefix(cur+i,m);if(n>=2&&n>best){best=n;expected=cur+i;}}
  assert(dm_present_batch_cursor(cur,m)==expected);
  assert(dm_present_batch_cursor(cur,m|0xffffff00u)==expected);
  checks++;
 }
 printf("%u exhaustive preflight cursor cases PASS\n",checks);
 assert(dm_present_batch_cursor(0,0x3c)==2);
 printf("controlled busy cursor: cached capacity 0 -> %u generated outputs\n",prefix(dm_present_batch_cursor(0,0x3c),0x3c)-1);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_selection_precedes_generation(self):
        s=(A/'gfx_vk_present.c').read_text()
        a=s.index('if (fg_capacity_check && !g_pace_source_recovery) g_pi=dm_present_batch_cursor(')
        self.assertLess(a,s.index('unsigned fg_capacity=',a))
        self.assertLess(a,s.index('int ng = dm_fg_frame',a))
        self.assertEqual(s.count('dm_present_batch_cursor('),1)
