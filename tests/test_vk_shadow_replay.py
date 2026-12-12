"""Regression coverage for RADV depth continuity and linear attachment writeback."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]
SRC=ROOT/'nxnative/dm/android/gfx_vk_exec.c'
class ShadowReplay(unittest.TestCase):
    def test_radv_does_not_get_default_adreno_lrz_touch(self):
        s=SRC.read_text()
        self.assertIn('V.driver_id == VK_DRIVER_ID_MESA_RADV ? 0 : 1',s)
    def test_radv_shadow_arrays_keep_depth_reuse_rule(self):
        s=SRC.read_text()
        self.assertIn('const int radv_shadow_array =',s)
        self.assertIn('(g_x_cutany && !radv_shadow_array)',s)
    def test_linear_writeback_only_stored_modified_color(self):
        s=SRC.read_text()
        body=s.split('static void lin_back(unsigned written) {',1)[1].split('\n}',1)[0]
        self.assertIn('P_ca[i].storeOp != VK_ATTACHMENT_STORE_OP_STORE',body)
        self.assertIn('!vk_linear_span(',body)
        self.assertIn('lin_back(P_color_cleared | P_color_drawn)',s)
