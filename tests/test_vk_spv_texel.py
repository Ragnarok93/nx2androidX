"""Recover sampled texel scalar classes from existing shader modules."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class TexelReflection(unittest.TestCase):
    def test_production_parser(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_spv_texel.h"
#define OP(n,o) (((n)<<16)|(o))
int main(void){
    uint32_t w[]={0x07230203,0x10000,0,64,0,
        OP(4,71),20,33,7, OP(4,71),20,34,0,
        OP(4,71),21,33,8, OP(4,71),21,34,0,
        OP(3,22),1,32, OP(4,21),2,32,1,
        OP(9,25),3,1,5,0,0,0,1,0,
        OP(9,25),4,2,5,0,0,0,1,0,
        OP(3,27),5,3, OP(4,28),6,4,31,
        OP(4,32),7,0,5, OP(4,32),8,0,6,
        OP(4,59),7,20,0, OP(4,59),8,21,0,
        OP(5,54),1,50,0,60};
    uint32_t n=sizeof w/sizeof *w;
    assert(dm_spv_texel_numeric(w,n,7,0)==1);
    assert(dm_spv_texel_numeric(w,n,8,0)==3);
    assert(!dm_spv_texel_numeric(w,n,7,1));
    assert(!dm_spv_texel_numeric(w,n,9,0));
    assert(!dm_spv_texel_numeric(w,n-1,7,0));
    w[27]=0; // signedness
    assert(dm_spv_texel_numeric(w,n,8,0)==2);
    w[27]=1;
    w[31]=1; // Dim2D, not DimBuffer
    assert(!dm_spv_texel_numeric(w,n,7,0));w[31]=5;
    w[35]=2; // storage, not sampled
    assert(!dm_spv_texel_numeric(w,n,7,0));w[35]=1;
    w[16]=7; // duplicate binding
    assert(!dm_spv_texel_numeric(w,n,7,0));w[16]=8;
    w[5]=OP(0,71);assert(!dm_spv_texel_numeric(w,n,7,0));
    assert(!dm_spv_texel_numeric(NULL,n,7,0));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_runtime_only_integration(self):
        s=(A/'gfx_vk_shader.c').read_text()
        self.assertIn('s->tbuf_numeric[i]=dm_spv_texel_numeric(w,nw,s->b[i].binding,0)',s)
        e=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('s->tbuf_numeric[i]-1',e)
        h=(A/'gfx_vk.h').read_text()
        self.assertIn('_Static_assert(sizeof(dmsv_bind) == 20',h)
