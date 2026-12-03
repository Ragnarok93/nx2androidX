"""Guest reconstruction may use disjoint allocations in a common NVN pool."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/'nxnative/dm/android'

class GuestPoolRanges(unittest.TestCase):
    def test_real_range_helper(self):
        code=r'''
#include <assert.h>
#include "spatial_upscaler.h"
int main(void){
    assert(spatial_guest_disjoint(1,0,4096,1,4096,8192));
    assert(spatial_guest_disjoint(1,4096,8192,1,0,4096));
    assert(!spatial_guest_disjoint(1,0,4096,1,4095,8192));
    assert(!spatial_guest_disjoint(1,0,4096,1,0,4096));
    assert(!spatial_guest_disjoint(1,0,8192,1,4096,1));
    assert(!spatial_guest_disjoint(1,-1,4096,1,4096,8192));
    assert(!spatial_guest_disjoint(1,0,0,1,4096,8192));
    assert(!spatial_guest_disjoint(0,0,4096,1,4096,8192));
    assert(!spatial_guest_disjoint(1,INT64_MAX,2,1,0,4096));
    assert(!spatial_guest_disjoint(1,0,4096,1,INT64_MAX,2));
    assert(spatial_guest_disjoint(1,0,4096,2,0,4096));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_certificate_and_alias_checks_remain(self):
        s=(A/'gfx_vk_exec.c').read_text().split('static void guest_check_source(',1)[1].split('static int tex_desc_for(',1)[0]
        self.assertIn('spatial_guest_disjoint(im->pool,im->off,im->size,dst->pool,dst->off,dst->size)',s)
        self.assertIn('!im->novl && !im->plain_alias_incomplete',s)
        self.assertIn('im->guest_clear_write == im->wseq',s)
        self.assertIn('im->guest_clear_frame == g_tex_frame + 1',s)
        self.assertIn('im->guest_clear_submit > g_guest_rejected_submit',s)
        self.assertIn('im->w < P_att[0].w && im->h < P_att[0].h',s)
        self.assertIn('vk_view_range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT',s)
        self.assertIn('im->img != dst->img',s)
