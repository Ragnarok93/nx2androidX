"""Tightly packed linear uploads use bulk copy without copying row padding."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class LinearPackagedCopy(unittest.TestCase):
    def test_tight_and_padded_rows(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_tex.c").read_text()
        start=source.index("static void pkg_copy_linear(")
        body=source[start:source.index("\n}",start)+2]
        upload=source.split("static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {",1)[1].split("\n}",1)[0]
        self.assertIn("pkg_copy_linear(dst,mem,pitch,stride,by*z);",upload)
        self.assertLess(upload.index("pkg_copy_linear(dst,mem,pitch,stride,by*z);"),upload.index("vkCmdCopyBufferToImage("))
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
static size_t calls;
static void *counted_copy(void *dst,const void *src,size_t n){++calls;return memcpy(dst,src,n);}
#define memcpy counted_copy
''' + body + r'''
#undef memcpy
static uint32_t rng=191;static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
int main(void){
    uint8_t a[65536],b[65536],ref[65536];
    for(size_t i=0;i<sizeof a;i++)a[i]=(uint8_t)rnd();
    for(unsigned k=0;k<20000;k++){
        size_t pitch=1+rnd()%128, stride=pitch+(k%2?rnd()%64:0),off=rnd()%16;
        uint32_t rows=1+rnd()%256;
        memset(b,0xcc,sizeof b);memset(ref,0xcc,sizeof ref);
        for(uint32_t y=0;y<rows;y++)memcpy(ref+off+(size_t)y*pitch,a+off+(size_t)y*stride,pitch);
        calls=0;pkg_copy_linear(b+off,a+off,pitch,stride,rows);
        assert(!memcmp(ref,b,sizeof b));
        assert(calls==(pitch==stride?1:rows));
    }
    calls=0;pkg_copy_linear(b,a,128,128,256);printf("Tight 256-row upload: %zu copy calls\n",calls);assert(calls==1);
    calls=0;pkg_copy_linear(b,a,128,160,256);assert(calls==256);
    calls=0;pkg_copy_linear(b,a,128,128,0);assert(calls==0);
    puts("20000 differential copy cases PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
