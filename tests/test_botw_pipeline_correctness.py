"""BOTW first-use pipeline correctness policy and standalone upgrade fallback."""
from pathlib import Path
from types import SimpleNamespace
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / 'nxnative/dm/android'
sys.path.insert(0, str(ANDROID / 'tools'))
import android_profile


class BotwPipelineCorrectness(unittest.TestCase):
    def profile(self, env):
        return SimpleNamespace(id='test', status='experimental', env=env,
                               overlay_table=lambda: [])

    def test_explicit_profile_policy_compiled(self):
        define = '#define DM_ANDROID_ASYNC_PIPE_DEFAULT'
        self.assertIn(define + ' "0"', android_profile.header(
            self.profile(['DM_NVN_ASYNC=1', 'DM_VK_ASYNC_PIPE=0'])))
        self.assertIn(define + ' "1"', android_profile.header(
            self.profile(['DM_VK_ASYNC_PIPE=1'])))
        self.assertNotIn(define, android_profile.header(
            self.profile(['DM_NVN_ASYNC=1'])))
        self.assertIn(define + ' "1"', android_profile.header(
            self.profile(['DM_VK_ASYNC_PIPE=0', 'DM_VK_ASYNC_PIPE=1'])))

    def test_compatibility_profile_compiled_fallback(self):
        define = '#define DM_ANDROID_RADV_BC4_DCC_COMPAT_DEFAULT'
        self.assertIn(define + ' "1"', android_profile.header(
            self.profile(['DM_RADV_BC4_DCC_COMPAT=1'])))
        self.assertIn(define + ' "0"', android_profile.header(
            self.profile(['DM_RADV_BC4_DCC_COMPAT=1', 'DM_RADV_BC4_DCC_COMPAT=0'])))
        self.assertNotIn(define, android_profile.header(self.profile([])))
        self.assertNotIn(define, android_profile.header(
            self.profile(['DM_RADV_BC4_DCC_COMPAT=invalid'])))
        front = (ANDROID / 'front_android.c').read_text()
        policy = 'if (!g_play) setenv("DM_RADV_BC4_DCC_COMPAT", DM_ANDROID_RADV_BC4_DCC_COMPAT_DEFAULT, 0);'
        self.assertLess(front.index(policy), front.index('env_file(p);'))

    def test_native_fifo_profile_fallback(self):
        define = '#define DM_ANDROID_NATIVE_FIFO_RECOVERY_DEFAULT'
        self.assertIn(define + ' "1"', android_profile.header(self.profile(['DM_VK_NATIVE_FIFO_RECOVERY=1'])))
        self.assertNotIn(define, android_profile.header(self.profile([])))
        front = (ANDROID / 'front_android.c').read_text()
        policy = 'if (!g_play) setenv("DM_VK_NATIVE_FIFO_RECOVERY", DM_ANDROID_NATIVE_FIFO_RECOVERY_DEFAULT, 0);'
        self.assertLess(front.index(policy), front.index('env_file(p);'))

    def test_botw_strict_without_disabling_replay_or_prewarm(self):
        rows = (ROOT / 'nxnative/dm/games/01007EF00011E000/android.tsv').read_text().splitlines()
        env = [r.split('\t', 1)[1] for r in rows if r.startswith('env\t')]
        self.assertEqual([r for r in env if r.startswith('DM_VK_ASYNC_PIPE=')],
                         ['DM_VK_ASYNC_PIPE=0'])
        self.assertIn('DM_NVN_ASYNC=1', env)
        self.assertIn('DM_RADV_BC4_DCC_COMPAT=1', env)
        self.assertIn('DM_VK_NATIVE_FIFO_RECOVERY=1', env)
        self.assertFalse(any(r.startswith('DM_VK_NOPREWARM=') for r in env))

    def test_runtime_upgrade_fallback_precedes_explicit_pack_override(self):
        front = (ANDROID / 'front_android.c').read_text()
        self.assertIn('#include "android_profile.h"', front)
        policy = 'if (!g_play) setenv("DM_VK_ASYNC_PIPE", DM_ANDROID_ASYNC_PIPE_DEFAULT, 0);'
        self.assertIn(policy, front)
        self.assertLess(front.index(policy), front.index('env_file(p);'))
        self.assertIn('#ifdef DM_ANDROID_ASYNC_PIPE_DEFAULT', front)

    def test_pending_draw_contract_is_preserved(self):
        replay = (ANDROID / 'gfx_vk_exec.c').read_text()
        self.assertIn('if (!g_async_pipe ||', replay)
        self.assertIn('vk_pipe_wait_locked(&g_pipes,k,&g_pipe_mu,&g_pipe_ready,allow_pending)', replay)
