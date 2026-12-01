"""Relocate the masked-clear shader's unique output without modifying other decorations."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MaskClearLocation(unittest.TestCase):
    def test_output_relocation(self):
        source = r'''#include <assert.h>
#include <string.h>
#include "gfx_vk_maskclear_location.h"
#define OP(wc,op) (((wc)<<16)|(op))
int main(void) {
    uint32_t original[]={0x07230203,0x10000,0,16,0,
        OP(4,71),2,30,0, /* unrelated input Location */
        OP(4,71),3,30,0, /* fragment output Location */
        OP(4,59),1,2,1, /* Input */
        OP(4,59),1,3,3}; /* Output */
    uint32_t words[sizeof original/sizeof *original];
    size_t n=sizeof words/sizeof *words;
    for(unsigned slot=0;slot<8;slot++) {
        memcpy(words,original,sizeof words);
        assert(vk_maskclear_relocate(words,n,slot));
        assert(words[12]==slot && words[8]==0);
        words[12]=0;
        assert(!memcmp(words,original,sizeof words));
    }
    memcpy(words,original,sizeof words);
    assert(!vk_maskclear_relocate(words,n,8));
    assert(!vk_maskclear_relocate(words,n-1,2));
    assert(!memcmp(words,original,sizeof words));
    words[12]=1; assert(!vk_maskclear_relocate(words,n,2));
    words[12]=0; words[17]=0; assert(!vk_maskclear_relocate(words,n,2));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)/'test.c'
            p.write_text(source)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
