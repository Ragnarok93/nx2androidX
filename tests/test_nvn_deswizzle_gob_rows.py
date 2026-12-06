"""Verify GOB-row batching against the original per-segment address formula."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class DeswizzleGobRows(unittest.TestCase):
    def test_bidirectional_and_padding(self):
        source=(ROOT/"nxnative/dm/gfx/tex/nvn_deswizzle.c").read_text()
        def fn(sig):
            i=source.index(sig)
            return source[i:source.index("\n}",i)+2]
        offset=fn("uint64_t nvn_bl_offset(").replace("    uint32_t bh", "    calls++;\n    uint32_t bh")
        helper=fn("static void move_rows(")
        self.assertIn("move_rows(bl,lin,pitch,row_bytes,rows,slices,lb,th,td,to_linear);",fn("static int move("))
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
static uint64_t calls;
''' + fn("static uint32_t gob_off(") + "\n" + offset + "\n" + helper + r'''
static void reference(uint8_t *bl,uint8_t *lin,size_t pitch,uint32_t row_bytes,uint32_t rows,uint32_t slices,uint32_t lb,unsigned th,unsigned td,int to_linear) {
    for (uint32_t z = 0; z < slices; z++)
        for (uint32_t y = 0; y < rows; y++) {
            uint8_t *row = lin + ((size_t)z * rows + y) * pitch;
            for (uint32_t x = 0; x < row_bytes; x += 16) {
                uint32_t n = row_bytes - x < 16 ? row_bytes - x : 16;
                uint8_t *p = bl + nvn_bl_offset(x, y, z, lb, rows, th, td);
                if (to_linear) memcpy(row + x, p, n); else memcpy(p, row + x, n);
            }
        }
}
static unsigned rng=993;static unsigned rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
static void test(uint32_t rb,uint32_t rows,uint32_t sl,uint32_t lb,unsigned th,unsigned td,size_t pitch,int report){
 uint64_t block=512ull<< (th+td),sz=(uint64_t)((lb+63)/64)*((rows+(8u<<th)-1)/(8u<<th))*((sl+(1u<<td)-1)/(1u<<td))*block;size_t n=pitch*rows*sl;
 uint8_t *a=malloc(sz+32),*b=malloc(sz+32),*c=malloc(sz+32),*x=malloc(n+32),*y=malloc(n+32);assert(a&&b&&c&&x&&y);for(size_t i=0;i<sz+32;i++)a[i]=rnd();memset(x,0xAB,n+32);memset(y,0xAB,n+32);
 calls=0;reference(a,x,pitch,rb,rows,sl,lb,th,td,1);uint64_t before=calls;calls=0;move_rows(a,y,pitch,rb,rows,sl,lb,th,td,1);assert(calls==((rows+7ull)/8)*sl);if(report){printf("address calls: %llu -> %llu\n",(unsigned long long)before,(unsigned long long)calls);fflush(stdout);assert(calls==((rows+7ull)/8)*sl);}assert(!memcmp(x,y,n+32));memset(b,0xcd,sz+32);memset(c,0xcd,sz+32);reference(b,x,pitch,rb,rows,sl,lb,th,td,0);move_rows(c,x,pitch,rb,rows,sl,lb,th,td,0);assert(!memcmp(b,c,sz+32));free(a);free(b);free(c);free(x);free(y);
}
int main(void){test(4096,1024,1,4096,4,0,4096,1);for(unsigned i=0;i<3000;i++){uint32_t rb=1+rnd()%257,rows=1+rnd()%33,sl=1+rnd()%9,lb=((rb+63)/64+(rnd()%3))*64;unsigned th=rnd()%6,td=rnd()%3;test(rb,rows,sl,lb,th,td,rb+rnd()%33,0);}puts("3000 bidirectional cases PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
