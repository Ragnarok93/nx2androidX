"""Exact GPU block aliases: exercise the production matching predicate."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class BlockAliasTest(unittest.TestCase):
    def test_full_storage_identity_and_block_grid(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_tex.c').read_text()
        start = source.index('static int bc_alias_match(')
        fn = source[start:source.index('\n}', start) + 2]
        harness = r'''
#include <stdint.h>
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
enum {VK_IMAGE_ASPECT_COLOR_BIT=1,VK_IMAGE_USAGE_TRANSFER_SRC_BIT=1,
      VK_IMAGE_USAGE_TRANSFER_DST_BIT=2,VK_IMAGE_VIEW_TYPE_2D=1,
      VK_IMAGE_VIEW_TYPE_2D_ARRAY=2};
typedef struct { int compressed,dec,is_int,bw,bh,bpb,vk; } vkfmt_t;
static const vkfmt_t fmt[]={{0,0,1,1,1,16,1},{1,0,0,4,4,16,2},
                            {1,1,0,4,4,16,3},{0,0,0,1,1,16,4}};
static const vkfmt_t *vk_fmt(int n) { return n>=0 && n<4 ? &fmt[n] : NULL; }
typedef struct vkimg { uint64_t pool; int64_t off,size; int img;
    void *rs_backing,*bc_of; unsigned d,samples,aspect,levels,layers,usage,vtype;
    int nvn_format,fmt; uint32_t w,h; } vkimg_t;
''' + fn + r'''
int main(void) {
    vkimg_t src={.pool=1,.size=20717568,.img=1,.d=1,.samples=1,.aspect=1,
                 .levels=1,.layers=1,.usage=3,.vtype=1,.w=1122,.h=1122,.fmt=1};
    vkimg_t dst=src; dst.img=2; dst.nvn_format=1; dst.w=dst.h=4488;dst.fmt=2;
    assert(bc_alias_match(&src,&dst));
    vkimg_t bad=dst; bad.off=16; assert(!bc_alias_match(&src,&bad));
    bad=dst; bad.pool=2; assert(!bc_alias_match(&src,&bad));
    bad=dst; bad.size--; assert(!bc_alias_match(&src,&bad));
    bad=dst; bad.w=4480; assert(!bc_alias_match(&src,&bad));
    bad=dst; bad.nvn_format=2; assert(!bc_alias_match(&src,&bad));
    bad=dst; bad.samples=2; assert(!bc_alias_match(&src,&bad));
    bad=dst; bad.levels=2; assert(!bc_alias_match(&src,&bad));
    bad=src; bad.nvn_format=3; assert(!bc_alias_match(&bad,&dst));
    bad=dst; bad.rs_backing=&src; assert(!bc_alias_match(&src,&bad));
    unsigned checks=0;
    for(unsigned w=1;w<=64;w++)for(unsigned h=1;h<=64;h++)for(int sf=1;sf<=4;sf++)for(int df=1;df<=4;df++){
        src.w=(w+3)/4;src.h=(h+3)/4;src.fmt=sf;dst.w=w;dst.h=h;dst.fmt=df;
        assert(bc_alias_match(&src,&dst)==(sf==1&&df==2));checks++;
    }
    src.fmt=1;dst.fmt=2;src.w=1u<<30;src.h=1;dst.w=UINT32_MAX;dst.h=1;
    assert(bc_alias_match(&src,&dst));src.w=1;dst.w=0;assert(!bc_alias_match(&src,&dst));
    printf("%u physical-format/block-grid combinations PASS; extreme/zero geometry PASS\n",checks);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            (p / 'bc.c').write_text(harness)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(p / 'bc.c'), '-o', str(p / 'bc')], check=True)
            subprocess.run([str(p / 'bc')], cwd=directory, check=True)
