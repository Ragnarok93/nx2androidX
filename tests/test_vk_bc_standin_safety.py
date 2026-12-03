"""BC stand-in eligibility must reject invalid extents and decoded views."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
ANDROID=ROOT/'nxnative/dm/android'

class BCStandinSafety(unittest.TestCase):
    def test_actual_standin_eligibility(self):
        source=(ANDROID/'gfx_vk_tex.c').read_text()
        start=source.index('static int bc_standin_ok(')
        helper=source[start:source.index('\n}',start)+2]
        code=r'''
#include <assert.h>
#include "gfx_vk_view_ranges.h"
#define VK_IMAGE_VIEW_TYPE_3D 2
typedef struct {uint32_t w,h,d,levels,samples,vtype;} vkimg_t;
typedef struct {unsigned compressed,dec,bw,bh,bpb;} vkfmt_t;
'''+helper+r'''
int main(void) {
    vkfmt_t bc={1,0,4,4,8},raw={0,0,1,1,8};
    vkimg_t im={32,32,32,6,1,VK_IMAGE_VIEW_TYPE_3D};
    uint32_t w=0,h=0;
    assert(bc_standin_ok(&im,&bc,&raw,1,&w,&h)&&w==8&&h==8);
    raw.dec=5;assert(!bc_standin_ok(&im,&bc,&raw,1,&w,&h));raw.dec=0;
    im.levels=33;assert(!bc_standin_ok(&im,&bc,&raw,1,&w,&h));
    im.levels=0;assert(!bc_standin_ok(&im,&bc,&raw,1,&w,&h));
    im.levels=6;im.d=0;assert(!bc_standin_ok(&im,&bc,&raw,1,&w,&h));
    im.d=32;im.w=0;assert(!bc_standin_ok(&im,&bc,&raw,1,&w,&h));
    im.w=UINT32_MAX;im.h=UINT32_MAX;im.levels=1;
    assert(bc_standin_ok(&im,&bc,&raw,1,&w,&h)&&w==1073741824u&&h==1073741824u);
    im.w=32;im.h=32;im.d=16;im.levels=6;
    assert(!bc_standin_ok(&im,&bc,&raw,1,&w,&h));
    im.levels=5;assert(bc_standin_ok(&im,&bc,&raw,1,&w,&h));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(ANDROID),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_view_record_failure_precedes_vulkan_creation(self):
        source=(ANDROID/'gfx_vk_tex.c').read_text()
        start=source.index('vview *nv = calloc(1, sizeof *nv);')
        block=source[start:source.index('nvn_hm_put(&g_views',start)]
        self.assertLess(block.index('if (!nv)'),block.index('vkCreateImageView('))
        self.assertIn('return VK_NULL_HANDLE;',block.split('vkCreateImageView(',1)[0])
        self.assertIn('if (r) { free(nv);',block)
