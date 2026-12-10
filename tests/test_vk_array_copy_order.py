"""Overlapping layer shifts must match memmove using disjoint Vulkan commands."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class ArrayCopyOrder(unittest.TestCase):
    def test_layer_shift_plan(self):
        code=r'''
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include "gfx_vk_transfer_bounds.h"
int main(void){unsigned cases=0,commands=0;
for(uint32_t src=0;src<64;src++)for(uint32_t dst=0;dst<64;dst++)for(uint32_t count=1;count<=64-(src>dst?src:dst);count++){
 if(src==dst)continue;
 unsigned a[64],want[64];for(unsigned i=0;i<64;i++)a[i]=want[i]=i;
 memmove(want+dst,want+src,count*sizeof *want);
 uint32_t left=count,offset=0;
 while(left){uint32_t start,n=dm_transfer_layer_chunk(src,dst,left,&start);assert(n&&n<=left);if(dst<src)start+=offset;
 assert(start+n<=count);assert(src+start+n<=dst+start||dst+start+n<=src+start);
 memcpy(a+dst+start,a+src+start,n*sizeof *a);left-=n;offset+=n;commands++;}
 assert(!memcmp(a,want,sizeof a));cases++;}
 printf("%u layer-range copies, %u disjoint commands PASS\n",cases,commands);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
