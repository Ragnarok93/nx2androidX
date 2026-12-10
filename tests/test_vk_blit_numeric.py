"""Vulkan blit numeric admission matches all signed/unsigned/noninteger combinations."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class BlitNumeric(unittest.TestCase):
    def test_numeric_classes(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_transfer_bounds.h"
int main(void){unsigned cases=0;for(int si=0;si<2;si++)for(int ss=0;ss<2;ss++)for(int di=0;di<2;di++)for(int ds=0;ds<2;ds++){
 int sc=si?(ss?2:1):0,dc=di?(ds?2:1):0;
 assert(dm_transfer_blit_numeric(si,ss,di,ds)==(sc==dc));cases++;
}printf("%u numeric format class combinations PASS\n",cases);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
