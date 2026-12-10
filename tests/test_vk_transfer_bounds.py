"""Guest transfer bounds and byte-stride conversion cannot wrap or truncate."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class TransferBounds(unittest.TestCase):
    def test_bounds_and_block_footprint(self):
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <limits.h>
#include "gfx_vk_transfer_bounds.h"
#include "gfx_vk_readback_span.h"
int main(void){
    assert(dm_transfer_layer(1,-1,1)==UINT32_MAX);
    assert(dm_transfer_layer(0,2,1)==2);
    assert(dm_transfer_layer(1,0,1)==1);
    assert(dm_transfer_layer(0,2,0)==0);
    assert(!dm_transfer_subresource(64,4,32,0,1));
    assert(!dm_transfer_subresource(2,4,0,3,2));
    assert(!dm_transfer_subresource(2,4,0,0,0));
    assert(!dm_transfer_subresource(2,4,0,UINT32_MAX,2));
    assert(dm_transfer_subresource(2,4,1,2,2));
    assert(!dm_transfer_axis(16,2,UINT32_MAX));
    assert(!dm_transfer_axis(16,-1,1));
    assert(!dm_transfer_axis(16,0,0));
    assert(dm_transfer_axis(16,12,4));
    uint32_t r,h;
    assert(!dm_transfer_pitch(8,4,4,16,17,0,&r,&h));
    assert(!dm_transfer_pitch(8,4,4,16,INT64_MAX-15,0,&r,&h));
    assert(!dm_transfer_pitch(8,4,4,16,32,65,&r,&h));
    assert(dm_transfer_pitch(7,4,4,16,32,64,&r,&h)&&r==8&&h==8);
    assert(dm_readback_span(7,7,1,3,r,h,4,4,16)==192);
    assert(dm_transfer_pitch(7,4,4,16,0,64,&r,&h)&&r==0&&h==8);
    assert(dm_transfer_pitch(7,4,4,16,0,0,&r,&h)&&!r&&!h);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_native_block_axes_and_reverse_mapping(self):
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_transfer_bounds.h"
int main(void){
 unsigned checks=0;
 for(unsigned d=1;d<=33;d++)for(int o=-1;o<=34;o++)for(unsigned n=0;n<=34;n++)for(unsigned b=1;b<=12;b++){
    int expected=o>=0&&(unsigned)o<d&&n&&n<=d-(unsigned)o&&(unsigned)o%b==0&&(n%b==0||(unsigned)o+n==d);
    assert(dm_transfer_block_axis(d,o,n,b)==expected);checks++;
 }
 assert(!dm_transfer_block_axis(10,0,4,0));
 printf("%u block-axis cases PASS\n",checks);checks=0;
 for(unsigned base=0;base<32;base++)for(unsigned count=1;count<=64;count++)for(unsigned i=0;i<count;i++){
    assert(dm_transfer_reverse_layer(base,count,i)==base+count-1-i);checks++;
 }
 assert(dm_transfer_reverse_layer(UINT32_MAX-3,4,0)==UINT32_MAX);
 printf("%u reversed layer mappings PASS\n",checks);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_overlap(self):
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_transfer_bounds.h"
int main(void){
 unsigned checks=0;
 for(unsigned a=0;a<12;a++)for(unsigned b=0;b<12;b++)for(unsigned an=1;an<=12;an++)for(unsigned bn=1;bn<=12;bn++){
   int expected=0;
   for(unsigned i=a;i<a+an;i++)for(unsigned j=b;j<b+bn;j++)expected|=i==j;
   assert(dm_transfer_overlap(a,an,b,bn)==expected);++checks;
 }
 assert(dm_transfer_overlap(UINT32_MAX-1,2,UINT32_MAX,1));
 assert(!dm_transfer_overlap(UINT32_MAX,1,0,1));
 assert(!dm_transfer_overlap(3,0,2,4));
 printf("%u interval overlap combinations PASS\n",checks);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_z_geometry(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_transfer_bounds.h"
int main(void){
 unsigned checks=0;
 for(unsigned layers=1;layers<=8;layers++)for(unsigned dim=1;dim<=8;dim++)for(int z=-1;z<=9;z++)for(int n=-1;n<=9;n++)for(unsigned base=0;base<=layers;base++){
   unsigned count=99,depth=99;int32_t off=99;
   int expected=n>=0&&z>=0&&base<layers;
   unsigned extent=n?n:1;
   if(expected)expected=layers>1?extent<=layers-base:(unsigned)z<dim&&extent<=dim-(unsigned)z;
   int actual=dm_transfer_z(layers,dim,base,z,n,&count,&off,&depth);
   assert(actual==expected);
   if(actual){assert(count==(layers>1?extent:1));assert(depth==(layers>1?1:extent));assert(off==(layers>1?0:z));}
   checks++;
 }
 printf("%u Z geometry cases PASS\n",checks);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_native_buffer_check_precedes_recording(self):
        src=(A/'gfx_vk_exec.c').read_text().split('static void copy_b2t(',1)[1].split('\n}',1)[0]
        check=src.index('vk_buf_at(c->src,bytes,&b,&o)')
        self.assertLess(src.index('bytes=dm_readback_span('),check)
        self.assertLess(check,src.index('vkCmdCopyBufferToImage('))
        self.assertLess(check,src.index('vkCmdCopyImageToBuffer('))
