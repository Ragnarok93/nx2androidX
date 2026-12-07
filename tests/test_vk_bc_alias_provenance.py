"""A stale GPU binding marker cannot authorize copying CPU-overwritten or superseded content."""
from pathlib import Path
import subprocess
import tempfile
import unittest

A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class BlockAliasProvenance(unittest.TestCase):
    def test_content_order(self):
        src=(A/'gfx_vk_tex.c').read_text()
        a=src.index('static int bc_alias_stale(')
        fn=src[a:src.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
enum {VK_IMAGE_LAYOUT_GENERAL=1,VK_CONTENT_GPU=1,VK_CONTENT_CPU=2};
typedef struct {uint64_t wseq,content_seq;unsigned gpu_w,content_kind,layout,compatible;} vkimg_t;
static int bc_alias_match(const vkimg_t *a,const vkimg_t *b){return a!=b&&a->compatible&&b->compatible;}
'''+fn+r'''
int main(int argc,char **argv){
 vkimg_t a={.wseq=7,.content_seq=8,.gpu_w=1,.content_kind=VK_CONTENT_GPU,.layout=1,.compatible=1},b={.layout=1,.compatible=1};
 assert(bc_alias_stale(&a,&b));
 if(argc>1 && argv[1][0]=='s'){a.content_kind=VK_CONTENT_CPU;a.content_seq=9;assert(!bc_alias_stale(&a,&b));}
 else if(argc>1 && argv[1][0]=='d'){b.content_seq=9;b.content_kind=VK_CONTENT_CPU;assert(!bc_alias_stale(&a,&b));}
 else {b.content_seq=7;assert(bc_alias_stale(&a,&b));b.content_seq=8;assert(!bc_alias_stale(&a,&b));b.content_seq=0;b.wseq=7;assert(!bc_alias_stale(&a,&b));b.wseq=0;b.compatible=0;assert(!bc_alias_stale(&a,&b));assert(!bc_alias_stale(0,&b));}
 puts("BC alias provenance PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            for args in (['source'],['dest'],[]):
                with self.subTest(args=args):
                    subprocess.run([str(exe),*args],check=True,timeout=5)
