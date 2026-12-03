"""Allocation and original-ID bounds in the production integer-image rewrite."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
SHADER=ROOT/'nxnative/dm/android/gfx_vk_shader.c'

class IntegerVariantBounds(unittest.TestCase):
    def test_production_helpers(self):
        s=SHADER.read_text()
        start=s.index('typedef struct { const uint32_t *w; uint32_t fn, bound,')
        end=s.index('// A variant of a fragment shader',start)
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
static unsigned alloc,fail;
static void *test_malloc(size_t n){return ++alloc==fail?NULL:malloc(n);}
static void *test_calloc(size_t n,size_t sz){return ++alloc==fail?NULL:calloc(n,sz);}
#define malloc test_malloc
#define calloc test_calloc
'''+s[start:end]+r'''
#define OP(n,op) (((n)<<16)|(op))
int main(void){
    uint32_t w[]={0x07230203,0x10000,0,16,0,OP(5,54),1,2,0,3,OP(1,56)};
    uint32_t n=sizeof w/sizeof w[0],out=0;
    uint32_t *p=spv_int_images(w,n,NULL,NULL,0,&out);
    assert(p&&out==n&&!memcmp(w,p,n*4));free(p);
    unsigned count=alloc;assert(count==6);
    for(fail=1;fail<=count;fail++){
        alloc=0;out=99;assert(!spv_int_images(w,n,NULL,NULL,0,&out)&&out==0);
    }
    fail=0;assert(!spv_int_images(w,4,NULL,NULL,0,&out));
    w[n-1]=OP(2,56);assert(!spv_int_images(w,n,NULL,NULL,0,&out));w[n-1]=OP(1,56);
    uint32_t ids[16]={0};spvi c={.w=w,.bound=20,.at=ids};
    assert(!spvi_type(&c,16,1)); // newly allocated ID is not an original declaration
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
