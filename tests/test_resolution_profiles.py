"""Exercise the renderer gates with each exported profile's settings."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'
sys.path.insert(0, str(DM / 'android/tools'))
import android_profile


def function(source, signature):
    i = source.index(signature)
    return source[i:source.index('\n}', i) + 2] + '\n'


class ResolutionProfiles(unittest.TestCase):
    def test_renderer_admission(self):
        replay = (DM / 'android/gfx_vk_exec.c').read_text()
        scope = (DM / 'android/gfx_vk_resolution_scope.inc').read_text()
        for path in ('rs_scope_try_begin', 'rs_scope_try_compute_begin'):
            entry = function(scope, 'static void ' + path + '(')
            self.assertIn('!rs_scope_replay_ready()', entry)
            for blocker in ('DM_GAME_RENDER_COND', 'g_lrz_touch', 'g_x_nflat'):
                self.assertNotIn(blocker, entry)
        self.assertIn('vertex_debug_mode(look->sh[0]->key)', function(scope, 'static int rs_scope_draw_proof('))
        code = r"""
#include <assert.h>
#include <stdlib.h>
#include "gfx_vk_resolution_live.h"
#include "gfx_vk_resolution_frame.h"
#include "nvn_dynres_policy.h"
static int job, g_rs_sync_snapshot, g_rc_skip, g_tf_on, g_bis_on, g_pd_state, g_x_listpasses;
static int g_x_tracepass=-1, g_td_off=-1, g_x_nobar, g_x_depth, g_x_color;
static int g_ubolog_key, g_x_logfs, g_x_nodispbar, g_lrz_touch, g_x_nflat, g_x_flat_mode[8];
static uint64_t g_x_flat[8];
static struct { int pass_open; } S;
static int nvn_replaying_job(void) {return job;}
static int vk_rs_cache_has_scaled(void) {return 0;}
static int slot0_fill_on(void) {return 0;}
"""
        code += function(replay, 'int vk_rs_live_available(')
        code += function(replay, 'static uint32_t vertex_debug_mode(')
        code += function(scope, 'static int rs_scope_replay_ready(')
        code += r"""
int main(int argc, char **argv) {
    (void)argv;
    if (argc>1) return vk_rs_live_available()!=0;
    assert(vk_rs_live_available());
    const char *flat=getenv("DM_VK_X_FLAT_VS");
    if (flat) {
        g_x_flat[0]=strtoull(flat,NULL,16); g_x_flat_mode[0]=8; g_x_nflat=1;
        assert(vertex_debug_mode(g_x_flat[0]) && !vertex_debug_mode(g_x_flat[0]^1));
    }
    assert(!rs_scope_replay_ready());
    for (int async=0;async<=1;async++) {
        job=async; g_rs_sync_snapshot=!async;
        for (g_lrz_touch=0;g_lrz_touch<=14;g_lrz_touch+=14) {
            assert(rs_scope_replay_ready());
            g_rc_skip=1; assert(!rs_scope_replay_ready()); g_rc_skip=0;
            g_tf_on=1; assert(!rs_scope_replay_ready()); g_tf_on=0;
            nx_rs_frame_state state={0,100};
            nx_rs_live_policy policy={0};
            for (unsigned p=75;p<=200;p+=5) {
                unsigned target=0;
                unsigned cfg=nx_rs_live_pack((nx_rs_live_config){NX_RS_FIXED,75,p});
                assert(nx_rs_live_update(&policy,cfg,60,p,0,0,0,&target));
                assert(nx_rs_frame_latch(&state,p,target,0,0)==NX_RS_FRAME_ACCEPT);
                assert(state.target==p);
            }
        }
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / 'profiles.c'
            c.write_text(code)
            binaries = {}
            for cond in ('0', '1'):
                exe = Path(tmp) / ('profiles' + cond)
                subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                                '-DDM_GAME_RENDER_COND=' + cond, '-I', DM / 'gfx/nvn',
                                c, '-o', exe], check=True)
                binaries[cond] = exe

            # A process per profile resets the runtime's once-per-launch cache.
            for path in sorted((DM / 'games').glob('*/game.tsv')):
                with self.subTest(profile=path.parent.name):
                    game = android_profile.game.Game(path.parent)
                    header = android_profile.game.header(game)
                    cond = re.search(r'#define DM_GAME_RENDER_COND ([01])', header)[1]
                    profile = android_profile.load(str(path.parent))
                    env = dict(row.split('=', 1) for row in profile.env) if profile else {}
                    subprocess.run([binaries[cond]], env=env, check=True)

            for cond, exe in binaries.items():
                for env in ({}, {'DM_DYN_SCALE': 'low'}, {'DM_DYN_SCALE': '0.8x'},
                            {'DM_RENDER_SCALE': '1.0'}, {'DM_RENDER_SCALE': '2'}):
                    subprocess.run([exe], env=env, check=True)
                for env in ({'DM_DYN_SCALE': '0.5'}, {'DM_DYN_SCALE': '0.95'},
                            {'DM_RENDER_SCALE': '0.75'}, {'DM_VK_RESOLUTION_LIVE': '0'},
                            {'DM_VK_RESOLUTION_TARGET_PERCENT': '125'}, {'DM_VK_RESOLUTION_ADAPTIVE': '1'}):
                    subprocess.run([exe, 'disabled'], env=env, check=True)
