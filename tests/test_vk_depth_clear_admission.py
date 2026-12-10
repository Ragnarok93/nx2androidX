"""Full-mask depth/stencil texture clears admit validated rectangles."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class DepthClearAdmission(unittest.TestCase):
    def test_aspects_and_geometry(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_transfer_bounds.h"
int main(void){unsigned n=0;for(unsigned m=0;m<16;m++)for(int g=0;g<3;g++)for(unsigned a=0;a<8;a++){
 int expected=(m==15&&(a==2||a==4||a==6))?g:0;
 assert(dm_depth_clear_mode(m,g,a)==expected);n++;
}printf("%u depth clear admission combinations PASS\n",n);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
