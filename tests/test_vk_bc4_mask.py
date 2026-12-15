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
    /* The original mask policy excludes these captured inputs. */
    assert(!vk_bc4_mask_shape(32,32,1,1,6,1,3072));
    assert(vk_bc_mask_input_shape(0x49,32,32,1,1,6,1,3072));
    assert(!vk_bc_mask_input_shape(0x49,32,32,32,1,6,1,18744));
    assert(!vk_bc_mask_input_shape(0x49,32,32,1,1,6,1,680));
    assert(!vk_bc_mask_input_shape(0x49,32,32,1,1,5,1,3072));
    assert(vk_bc_mask_input_shape(0x4b,64,64,1,1,1,1,4096));
    assert(vk_bc_mask_input_shape(0x4b,32,32,1,1,1,1,1024));
    assert(vk_bc_mask_input_shape(0x4b,128,128,1,1,8,1,24064));
    assert(vk_bc_mask_input_shape(0x4b,64,64,1,1,7,1,7680));
    assert(vk_bc_mask_input_shape(0x4b,256,64,1,1,9,1,26112));
    assert(vk_bc_mask_input_shape(0x4b,256,256,1,1,9,1,89600));
    assert(!vk_bc_mask_input_shape(0x4b,64,64,1,1,8,1,7680));
    assert(!vk_bc_mask_input_shape(0x4b,256,64,1,1,9,1,1024));
    assert(vk_bc_mask_input_shape(0x49,64,64,1,1,7,1,5120));
    assert(vk_bc_mask_input_shape(0x49,1024,1024,1,1,11,1,701440));
    assert(!vk_bc_mask_input_shape(0x49,1024,1024,1,1,10,1,701440));
    assert(!vk_bc_mask_input_shape(0x49,1024,1024,1,1,12,1,701440));
    assert(!vk_bc_mask_input_shape(0x49,1024,1024,1,1,11,1,699055));
    assert(!vk_bc_mask_input_shape(0x49,1024,1024,1,1,11,1,701441));
    assert(!vk_bc_mask_input_shape(0x49,1024,512,1,1,11,1,701440));
    assert(!vk_bc_mask_input_shape(0x49,1024,1024,1,2,11,1,701440));
    assert(!vk_bc_mask_input_shape(0x49,1024,1024,1,1,11,4,701440));
    assert(!vk_bc_mask_input_shape(0x49,512,512,1,1,10,1,177152));
    assert(vk_bc_mask_bytes_current(17,17,17));
    assert(!vk_bc_mask_bytes_current(17,18,17));
    assert(!vk_bc_mask_bytes_current(17,17,18));
    assert(!vk_bc_mask_input_shape(0x4b,64,64,1,1,1,1,4095));
    assert(!vk_bc_mask_input_shape(0x4b,64,64,1,2,1,1,8192));
    assert(!vk_bc_mask_input_shape(0x4b,512,512,1,1,1,1,262144));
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
        self.assertIn('vk_bc_mask_bytes_current(im->pkg_hash,snapshot_hash,pkg_hash(t->mem,t->L.size))',s)
        self.assertIn('uint64_t snapshot_hash=pkg_hash(snapshot,t->L.size)',s)
        self.assertIn('nvn_bc_decode(t->d.format,w,h,1',s)
        self.assertIn('for (unsigned lv=0;lv<nlv;lv++)',s)
        self.assertIn('VK_FORMAT_R8G8_UNORM',s)
        self.assertIn('bc4_mask_drop(im); bc_cache_charge(im, 0)',s)
        self.assertIn('if (im->bc4_mask_seq) { im->bc4_mask_seq=0; g_tex_gen++; }',s)
        self.assertIn('swz.a==VK_COMPONENT_SWIZZLE_R',s)
