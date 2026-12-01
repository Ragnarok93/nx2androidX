"""View selection and attachment extent must use the same bounded subresources."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT/'nxnative/dm/android'


class ViewRanges(unittest.TestCase):
    def run_c(self, body):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)/'test.c'
            p.write_text(body)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-Wno-misleading-indentation','-Wno-unused-variable',
                            '-fsanitize=undefined','-fno-sanitize-recover=all',
                            '-I',str(ANDROID),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_normalized_view_ranges(self):
        src = (ANDROID/'gfx_vk_tex.c').read_text()
        start = src.index('    uint32_t lv0 = vw && vw->set_levels')
        end = src.index('    // A block-compressed image drawn into',start)
        header = '#include "gfx_vk_view_ranges.h"\n' if (ANDROID/'gfx_vk_view_ranges.h').exists() else ''
        self.run_c(r'''#include <stdint.h>
#include <assert.h>
#define VK_NULL_HANDLE 0
#define VK_IMAGE_VIEW_TYPE_3D 3
''' + header + r'''
typedef struct {uint32_t levels,layers,d,vtype;} Image;
typedef struct {int set_levels,set_layers;uint32_t base_level,nlevels,min_layer,nlayers;} View;
static int resolve(const Image *im,const View *vw,int as_attachment,uint32_t *out){
''' + src[start:end] + r'''
    out[0]=lv0;out[1]=nlv;out[2]=ly0;out[3]=nly;return 1;
}
int main(void){
    Image im={4,8,64,0}; View v={1,1,2,UINT32_MAX,3,UINT32_MAX}; uint32_t o[4];
    assert(resolve(&im,&v,0,o));assert(o[0]==2 && o[1]==2 && o[2]==3 && o[3]==5);
    v.base_level=UINT32_MAX;v.min_layer=UINT32_MAX;v.nlevels=v.nlayers=0;
    assert(resolve(&im,&v,0,o));assert(o[0]==3 && o[1]==1 && o[2]==7 && o[3]==1);
    assert(resolve(&im,0,0,o));assert(o[0]==0 && o[1]==4 && o[2]==0 && o[3]==8);
    im.vtype=3;v.base_level=2;v.min_layer=8;v.nlayers=0;
    assert(resolve(&im,&v,1,o));assert(o[0]==2 && o[2]==8 && o[3]==8);
    im.levels=64;v.base_level=63;
    assert(resolve(&im,&v,1,o));assert(o[0]==63 && o[2]==0 && o[3]==1);
    im.levels=0;assert(!resolve(&im,&v,1,o));
    im.levels=4;im.layers=0;assert(!resolve(&im,&v,0,o));
    return 0;
}''')

    def test_attachment_extents_follow_resolved_view(self):
        src = (ANDROID/'gfx_vk_exec.c').read_text()
        lines = src.splitlines()
        # The two identical extent calculations follow the colour and depth mip selection.
        extents = [(lines[i-1],v) for i,v in enumerate(lines) if 'uint32_t iw = ' in v and 'ih = ' in v and 'im->w' in v and 'uint32_t lv = ' in lines[i-1]]
        self.assertEqual(len(extents),2)
        header = '#include "gfx_vk_view_ranges.h"\n' if (ANDROID/'gfx_vk_view_ranges.h').exists() else ''
        for mip,extent in extents:
            self.run_c(r'''#include <stdint.h>
#include <assert.h>
''' + header + r'''
static struct {uint32_t baseMipLevel;} vk_view_range;
static struct {int rt_has_cview[8],rt_has_dview;struct {int set_levels;uint32_t base_level;} rt_cview[8],rt_dview;} S;
int main(void){
    int i=0;struct {uint32_t w,h;} image={128,64},*im=&image;
    S.rt_has_cview[0]=S.rt_has_dview=1;S.rt_cview[0].set_levels=S.rt_dview.set_levels=1;
    S.rt_cview[0].base_level=S.rt_dview.base_level=63;vk_view_range.baseMipLevel=3;
''' + mip + '\n' + extent + r'''
    assert(iw==16 && ih==8);return 0;
}''')
