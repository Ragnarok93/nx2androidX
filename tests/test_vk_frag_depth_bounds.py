"""Exercise fragment-depth rewrite allocation failures and instruction bounds."""
from pathlib import Path
import subprocess
import tempfile
import unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class FragmentDepthBounds(unittest.TestCase):
    def test_real_rewrite(self):
        s=(A/'gfx_vk_shader.c').read_text()
        decl=s[s.index('typedef struct { const uint32_t *w; uint32_t fn, bound,'):s.index('enum { SPVI_R32')]
        rewrite=s[s.index('static uint32_t *spv_frag_depth('):s.index('// DM_VK_SPV_DIR')]
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
static unsigned calls,fail;
static void *mock_malloc(size_t n){return ++calls==fail?NULL:malloc(n);}
#define malloc mock_malloc
'''+decl+rewrite+r'''
#define OP(n,o) (((n)<<16)|(o))
int main(void){
    uint32_t w[]={0x07230203,0x10000,0,32,0,
        OP(5,15),4,10,0x6e69616d,0,
        OP(2,19),1,OP(3,33),2,1,
        OP(5,54),1,10,0,2,OP(2,248),11,OP(1,253),OP(1,56)};
    uint32_t n=sizeof w/sizeof w[0],out=77;
    uint32_t *p=spv_frag_depth(w,n,&out);
    assert(p&&out>n&&p[3]>w[3]);free(p);
    uint32_t early[sizeof w/sizeof w[0]+3];
    memcpy(early,w,10*sizeof(uint32_t));
    early[10]=OP(3,16);early[11]=10;early[12]=9;
    memcpy(early+13,w+10,(n-10)*sizeof(uint32_t));
    out=77;assert(!spv_frag_depth(early,n+3,&out)&&!out);
    for(fail=1;fail<=2;fail++){calls=0;out=77;assert(!spv_frag_depth(w,n,&out)&&!out);}
    fail=0;assert(!spv_frag_depth(NULL,n,&out)&&!out);
    assert(!spv_frag_depth(w,4,&out)&&!out);
    assert(!spv_frag_depth(w,n,NULL));
    w[n-1]=OP(2,56);assert(!spv_frag_depth(w,n,&out)&&!out);w[n-1]=OP(1,56);
    w[15]=OP(4,54);assert(!spv_frag_depth(w,n,&out));w[15]=OP(5,54);
    w[7]=32;assert(!spv_frag_depth(w,n,&out));w[7]=10;
    w[3]=UINT32_MAX;assert(!spv_frag_depth(w,n,&out));w[3]=32;
    w[0]=0;assert(!spv_frag_depth(w,n,&out));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
