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
    def test_xclipse_batched_replay(self):
        import subprocess
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            exe=Path(d)/"batch"
            subprocess.run(["cc","-std=c11","-Werror","-I",SRC.parent,"-x","c","-","-o",exe],
                           text=True,check=True,input=r"""
#include <assert.h>
#include "gfx_vk_replay_config.h"
int main(void) {
    int tail=vk_replay_tail_draws(128,1,0x144d,"1");
    assert(tail==384);
    assert(vk_replay_tail_draws(128,0,0x144d,"1")==128);
    assert(vk_replay_tail_draws(128,1,0x1002,"1")==128);
    assert(vk_replay_tail_draws(128,1,0x144d,NULL)==128);
    assert(vk_replay_tail_draws(128,1,0x144d,"0")==128);
    assert(vk_replay_tail_draws(0,1,0x144d,"1")==0);
    assert(vk_replay_tail_draws(32,1,0x144d,"1")==32);
    assert(vk_replay_draw_limit(128,tail,6,32)==128);
    // Replay pass boundaries from the docked scene. The first three
    // groups are unchanged. Only batch at a subsequent pass boundary.
    unsigned groups[]={304,181,153,1185,239,181,226,153,128,161,214,149,191,178,233,245};
    int cuts=0,draws=0;
    for (int i=0;i<16;i++) {
        draws+=groups[i];
        if (draws>=vk_replay_draw_limit(128,tail,cuts,0)) {
            ++cuts;
            draws=0;
        }
        if (i<3) assert(cuts==i+1);
    }
    assert(cuts==8 && draws==245);
    return 0;
}
""")
            subprocess.run([exe],check=True)

    def test_runtime_only_profile_fallback(self):
        import subprocess
        import sys
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            header=Path(d)/"android_profile.h"
            subprocess.run([sys.executable,SRC.parent/"tools/android_profile.py","header",
                            "01007EF00011E000",header],check=True)
            self.assertIn('#define DM_ANDROID_RADV_TAIL_BATCH_DEFAULT "1"',header.read_text())
        front=(SRC.parent/"front_android.c").read_text()
        self.assertLess(front.index('setenv("DM_VK_RADV_TAIL_BATCH"'),front.index("env_file(p);"))
