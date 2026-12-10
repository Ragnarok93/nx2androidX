"""Promote complete physical channel masks without expanding absent channels."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class ClearNativeChannels(unittest.TestCase):
    def test_mask_normalization(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_transfer_bounds.h"
int main(void){unsigned checks=0;for(unsigned m=0;m<256;m++)for(unsigned c=1;c<16;c++){
 unsigned s=m&c;unsigned expected=s==c?15:s;
 assert(dm_transfer_clear_mask(m,c)==expected);checks++;
}printf("%u channel-mask cases PASS\n",checks);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
