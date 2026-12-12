"""Replay admission for the three captured BOTW lighting-resolve shader keys."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class ShadowDepthPolicy(unittest.TestCase):
    def test_exact_read_only_depth_route(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_shadow_depth_policy.h"
int main(void) {
 const uint64_t keys[]={UINT64_C(0xd5e832b905b4de22),UINT64_C(0x324abc22514a77f8),UINT64_C(0x61bc2dfc1dbf2b6c)};
 for(unsigned i=0;i<3;i++) {
  uint64_t k=keys[i];
  assert(vk_shadow_late_depth(1,1,k,1,1,1,1,0,0,0,0,2138,2138));
  assert(vk_shadow_late_depth(1,1,k,1,1,1,1,0,0,0,0,2138,2136));
  assert(!vk_shadow_late_depth(0,1,k,1,1,1,1,0,0,0,0,2138,2138));
  assert(!vk_shadow_late_depth(1,0,k,1,1,1,1,0,0,0,0,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,0,1,1,1,0,0,0,0,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,1,3,1,1,0,0,0,0,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,1,1,4,1,0,0,0,0,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,1,1,1,0,0,0,0,0,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,1,1,1,1,1,0,0,0,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,1,1,1,1,0,1,0,0,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,1,1,1,1,0,0,1,0,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,1,1,1,1,0,0,0,1,2138,2138));
  assert(!vk_shadow_late_depth(1,1,k,1,1,1,1,0,0,0,0,2138,0));
  assert(!vk_shadow_late_depth(1,1,k,1,1,1,1,0,0,0,0,2138,2135));
  assert(!vk_shadow_late_depth(1,1,k,1,1,1,1,0,0,0,0,2138,2139));
 }
 assert(!vk_shadow_late_depth(1,1,1,1,1,1,1,0,0,0,0,2138,2138));
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
    def test_replay_integration(self):
        s=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('DM_VK_RADV_SHADOW_LATE_DEPTH',s)
        self.assertIn('k.fdz |= late_shadow;',s)
        self.assertIn('dim->fdz_frame',s)
