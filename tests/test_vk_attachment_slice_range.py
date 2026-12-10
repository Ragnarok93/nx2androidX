"""Volume attachment view bounds use mip depth, not image array layer count."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class AttachmentSliceRange(unittest.TestCase):
    def test_slice_bounds(self):
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_transfer_bounds.h"
int main(void) {
 unsigned cases=0;
 for(unsigned v=0;v<2;v++) for(unsigned l=1;l<=8;l++) for(unsigned d=1;d<=16;d++) for(unsigned mip=0;mip<=5;mip++) for(unsigned base=0;base<=17;base++) for(unsigned n=0;n<=17;n++) {
  unsigned lim=v?(d>>mip?d>>mip:1):l;
  int expected=mip<5&&n&&base<lim&&n<=lim-base;
  assert(dm_transfer_attachment_range(5,l,d,mip,base,n,v)==expected);cases++;
 }
 assert(!dm_transfer_attachment_range(100,1,16,32,0,1,1));
 printf("%u attachment slice bounds PASS\n",cases);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
