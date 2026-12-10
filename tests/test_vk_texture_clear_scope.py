"""A whole-mip clear is legal only for the full spatial extent and channel mask."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class TextureClearScope(unittest.TestCase):
    def test_clear_region_admission(self):
        code=r'''
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include "gfx_vk_transfer_bounds.h"
int main(void){unsigned checks=0; for(unsigned w=1;w<=8;w++)for(unsigned h=1;h<=5;h++)for(int x=-1;x<=8;x++)for(int y=-1;y<=5;y++)for(unsigned nx=0;nx<=9;nx++)for(unsigned ny=0;ny<=6;ny++)for(unsigned mask=0;mask<16;mask++){
 int valid=mask&&x>=0&&y>=0&&nx&&ny&&(uint64_t)(unsigned)x+nx<=w&&(uint64_t)(unsigned)y+ny<=h;
 int expected=!valid?0:(x==0&&y==0&&nx==w&&ny==h&&mask==15?1:2);
 assert(dm_transfer_clear_mode(w,h,1,x,y,0,nx,ny,1,mask)==expected);checks++;
 } for(unsigned d=1;d<=16;d++)for(int z=-1;z<=16;z++)for(unsigned n=0;n<=17;n++){
 int valid=z>=0&&n&&(uint64_t)(unsigned)z+n<=d;
 int expected=!valid?0:(z==0&&n==d?1:2);
 assert(dm_transfer_clear_mode(8,8,d,0,0,z,8,8,n,15)==expected);checks++;
 }printf("%u clear region/mask cases PASS\n",checks);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
