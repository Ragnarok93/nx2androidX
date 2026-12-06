"""Fixed-size GOB tail segments preserve exact bytes and avoid variable copies."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class DeswizzleGobTail(unittest.TestCase):
    def test_tail_coverage_and_fixed_copies(self):
        source=(ROOT/"nxnative/dm/gfx/tex/nvn_deswizzle.c").read_text()
        i=source.index("static inline void gob_tail(")
        body=source[i:source.index("\n}",i)+2]
        self.assertIn("gob_tail(p,l,row_bytes-full,to_linear);",source)
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
static unsigned variable_copies;
#define memcpy(d,s,n) (variable_copies += !__builtin_constant_p(n), memcpy((d),(s),(n)))
''' + body + r'''
#undef memcpy
static uint32_t rng=0x1234876;
static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
static uint32_t gob_off(uint32_t x,uint32_t y){
    return (x%64/32)*256+(y%8/2)*64+(x%32/16)*32+(y%2)*16+x%16;
}
static void ref(uint8_t *p,uint8_t *l,uint32_t n,unsigned y,int dir){
    for(unsigned x=0;x<n;x++){
        if(dir)l[x]=p[gob_off(x,y)];
        else p[gob_off(x,y)]=l[x];
    }
}
int main(void){
    for(unsigned k=0;k<32;k++)
    for(unsigned n=1;n<64;n++)
    for(unsigned y=0;y<8;y++)
    for(int dir=0;dir<2;dir++){
        uint8_t a[545],b[545],c[96],d[96];
        for(unsigned j=0;j<sizeof a;j++)a[j]=rnd();
        for(unsigned j=0;j<sizeof c;j++)c[j]=rnd();
        memcpy(b,a,sizeof a);memcpy(d,c,sizeof c);
        unsigned pa=rnd()%16,la=rnd()%16;
        ref(a+pa,c+la,n,y,dir);
        variable_copies=0;
        gob_tail(b+pa+(y/2)*64+(y%2)*16,d+la,n,dir);
        assert(variable_copies==!!(n%16));
        assert(!memcmp(a,b,sizeof a)&&!memcmp(c,d,sizeof c));
    }
    puts("32256 tail-width, row, direction, alignment and padding cases PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            # O0 makes the constant-copy check independent of call-site specialization.
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O0",
                            "-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
