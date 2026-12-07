"""Linear upload pitch follows NVN layout, including implicit alignment."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/'nxnative/dm/android'
NVN=ROOT/'nxnative/dm/gfx/nvn'
class LinearSpan(unittest.TestCase):
    def test_layout_agreement_and_bounds(self):
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include "nvn_tex.h"
#include "gfx_vk_linear_span.h"
int main(void){
    size_t stride,span;
    for(unsigned flags=0x10;flags<=0x50;flags+=0x40)
      for(unsigned w=1;w<257;w++)
        for(unsigned h=1;h<17;h++){
            nvn_texdesc d={.target=1,.format=0x25,.flags=flags,.width=w,.height=h,.depth=1,.levels=1};
            nvn_texlayout l;nvn_tex_layout(&d,&l);
            assert(vk_linear_span((uint64_t)w*l.bpb,0,l.align,h,l.size,&stride,&span));
            assert(stride*h==l.size&&span==(h-1)*stride+w*l.bpb);
            assert(!vk_linear_span((uint64_t)w*l.bpb,0,l.align,h,span-1,&stride,&span));
        }
    assert(vk_linear_span(12,20,32,3,52,&stride,&span)&&stride==20&&span==52);
    assert(vk_linear_span(12,0,1,3,36,&stride,&span)&&stride==12&&span==36);
    assert(!vk_linear_span(12,8,32,3,96,&stride,&span));
    assert(!vk_linear_span(12,0,3,3,96,&stride,&span));
    assert(!vk_linear_span(12,0,32,0,96,&stride,&span));
    assert(!vk_linear_span(UINT64_MAX,0,32,1,UINT64_MAX,&stride,&span));
    assert(!vk_linear_span(4,4,32,UINT64_MAX,UINT64_MAX,&stride,&span));
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-fsanitize=undefined','-fno-sanitize-recover=all',
                            '-I',str(A),'-I',str(NVN),str(p),str(NVN/'nvn_tex.c'),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        s=(A/'gfx_vk_tex.c').read_text()
        pkg=s.split('static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {',1)[1].split('static int packaged_tex(',1)[0]
        self.assertLess(pkg.index('!vk_linear_span('),pkg.index('vk_scratch_try(slab,'))
        linear=s.split('static int lin_copy(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {',1)[1].split('\n}',1)[0]
        self.assertLess(linear.index('!vk_linear_span('),linear.index('!vk_buf_at('))
