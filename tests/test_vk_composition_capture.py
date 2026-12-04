"""Replay the retained BOTW composition extents against production snapshot selection."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ANDROID = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'
HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include "gfx_vk_passdump_plan.h"
#define VK_IMAGE_ASPECT_DEPTH_BIT 2
#define VK_IMAGE_ASPECT_STENCIL_BIT 4
static struct {int ncol; uint32_t pass_w, pass_h, daspect;} S;
static struct {int imageView;} P_ca[8];
static struct {int im;} P_att[8];
static int P_alias[8];
static uint64_t g_pass_draws, g_pass_blended_draws;
static int g_pd_prepass_written, g_pd_mrt_written=1, g_pd_small_effect_passes=2, g_pd_effect_passes=8;
static int g_pd_composition_base_written, g_pd_composition_passes;
static uint32_t g_pd_scene_w=1440,g_pd_scene_h=810;
static int copies, available=1;
static int pass_dump_bound_depth(int aspect) {(void)aspect; return 0;}
static int pass_dump_color(int slot) {assert(slot==0); if (!available) return 0; ++copies; return 1;}
'''
MAIN = r'''
static void pass(uint32_t w,uint32_t h,unsigned draws,unsigned blended,unsigned depth) {
    S.pass_w=w; S.pass_h=h; S.daspect=depth;
    g_pass_draws=draws; g_pass_blended_draws=blended;
    pass_dump_full_attachments();
}
int main(void) {
    S.ncol=1; P_ca[0].imageView=P_att[0].im=1;
    pass(720,405,19,19,0); assert(copies==0); // early effects quota exhausted
    pass(1920,1080,1,0,2); assert(copies==0); // depth-bearing scene draw
    available=0;
    pass(1920,1080,1,0,0); assert(copies==0 && !g_pd_composition_base_written);
    available=1;
    pass(1920,1080,1,0,0); assert(copies==1); // pre-HUD composite (175)
    pass(1920,1080,6,6,0); assert(copies==1); // small intermediate HUD batch (188)
    pass(1920,1080,3,3,0); assert(copies==1); // intermediate batch (190)
    pass(1920,1080,43,43,0); assert(copies==2); // main HUD (197)
    pass(288,288,16,16,0); assert(copies==2); // offscreen UI mask (201)
    available=0;
    pass(1920,1080,19,19,0); assert(copies==2 && g_pd_composition_passes==1);
    available=1;
    pass(1920,1080,19,19,0); assert(copies==3); // final HUD (202)
    pass(1920,1080,1,0,0); assert(copies==3); // final copy (203)
    pass(1920,1080,30,30,0); assert(copies==3); // bounded independent quota
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class CompositionCapture(unittest.TestCase):
    def test_late_hud_survives_exhausted_early_effect_quota(self):
        source = (ANDROID / 'gfx_vk_exec.c').read_text()
        start = source.index('static void pass_dump_full_attachments(void) {')
        end = source.index('static void pass_dump_effects(void)', start)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'case.c'
            exe = path.with_suffix('')
            path.write_text(HARNESS + source[start:end] + MAIN)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(ANDROID),str(path),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10,cwd=tmp)
