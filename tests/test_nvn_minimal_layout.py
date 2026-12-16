"""Validate real NVN layout and texel writes against compact allocations."""
import subprocess
import tempfile
import unittest
from pathlib import Path

GFX = Path(__file__).resolve().parents[1] / "nxnative/dm/gfx"


class MinimalLayout(unittest.TestCase):
    def test_layer_bounds(self):
        with tempfile.TemporaryDirectory() as path:
            exe = Path(path) / "layout"
            subprocess.run(["cc", "-std=gnu11", "-O2", "-I", GFX, "-x", "c", "-",
                            GFX / "nvn/nvn_tex.c", GFX / "tex/nvn_deswizzle.c",
                            "-o", exe], input=HARNESS, text=True, check=True)
            subprocess.run([exe], check=True)


HARNESS = r"""
#include <assert.h>
#include <string.h>
#include "tex/nvn_deswizzle.h"
int main(void) {
    nvn_texdesc d = {.width=320,.height=320,.depth=1,.format=0x39,.target=1};
    nvn_texlayout l;
    nvn_tex_layout(&d,&l);
    assert(l.size==245760 && l.tileH==4);
    d.flags=0x200;
    nvn_tex_layout(&d,&l);
    assert(l.size==204800 && !l.tileH);
    unsigned char source[204800], result[204800], store[245760];
    memset(store,0xa5,sizeof store);
    for (unsigned i=0;i<sizeof source;i++) source[i]=(i*7+i/640)%251;
    assert(!nvn_swizzle(&d,0,0,source,640,store));
    for (unsigned i=204800;i<sizeof store;i++) assert(store[i]==0xa5);
    assert(!nvn_deswizzle(&d,0,0,store,result,640));
    assert(!memcmp(source,result,sizeof source));
    d.pkg_block_h=5;
    nvn_tex_layout(&d,&l);
    assert(l.size==245760 && l.tileH==4);
    d.pkg_block_h=0; d.flags|=0x20;
    nvn_tex_layout(&d,&l);
    assert(l.tileH && !(l.size%65536));
    d.flags=0x200; d.width=d.height=256;
    nvn_tex_layout(&d,&l);
    assert(l.tileH==4 && l.size==131072);
    d.target=4; d.depth=3; d.levels=4;
    nvn_tex_layout(&d,&l);
    assert(!l.tileH && l.layer_size==174080 && l.size==522240);
    uint64_t off,len;
    assert(nvn_tex_level_slice(&d,&l,1,2,&off,&len));
    assert(off==479232 && len==32768);
    d.target=2; d.depth=5; d.levels=1;
    nvn_tex_layout(&d,&l);
    assert(!l.tileD && l.size==5*131072);
    return 0;
}
"""
