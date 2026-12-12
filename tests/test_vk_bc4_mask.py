"""Scope the BC4 alpha fallback to complete CPU uploads, never GPU noise."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/'nxnative/dm/android'
class BC4Mask(unittest.TestCase):
    def test_policy(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_bc4_mask_policy.h"
int main(void) {
    assert(vk_bc4_mask_shape(64,64,1,1,1,1,2048));
    assert(vk_bc4_mask_shape(48,48,1,1,1,1,2048));
    assert(vk_bc4_mask_shape(16,32,1,1,1,1,512));
    assert(!vk_bc4_mask_shape(32,32,32,1,6,1,18744));
    assert(!vk_bc4_mask_shape(64,64,1,3,1,1,6144));
    assert(!vk_bc4_mask_shape(64,64,1,1,2,1,4096));
    assert(!vk_bc4_mask_shape(64,64,1,1,1,4,2048));
    assert(!vk_bc4_mask_shape(64,64,1,1,1,1,2047));
    assert(!vk_bc4_mask_shape(512,64,1,1,1,1,16384));
    assert(!vk_bc4_mask_shape(64,64,1,1,1,1,65537));
    assert(vk_bc4_mask_current(7,7,0,0,0));
    assert(!vk_bc4_mask_current(7,6,0,0,0));
    assert(!vk_bc4_mask_current(0,0,0,0,0));
    assert(!vk_bc4_mask_current(7,7,1,0,0));
    assert(!vk_bc4_mask_current(7,7,0,1,0));
    assert(!vk_bc4_mask_current(7,7,0,0,1));
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c'; p.write_text(code); exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
    def test_replay_contract(self):
        s=(A/'gfx_vk_tex.c').read_text()
        self.assertIn('complete && (batch_color || mask_upload)',s)
        self.assertIn('role==VK_VIEW_SAMPLE && aspect==VK_IMAGE_ASPECT_COLOR_BIT',s)
        self.assertIn('pkg_hash(snapshot,t->L.size)!=im->pkg_hash',s)
        self.assertIn('nvn_bc_decode(0x49,im->w,im->h,1',s)
        self.assertIn('bc4_mask_drop(im); bc_cache_charge(im, 0)',s)
        self.assertIn('if (im->bc4_mask_seq) { im->bc4_mask_seq=0; g_tex_gen++; }',s)
        self.assertIn('swz.a!=VK_COMPONENT_SWIZZLE_R',s)
