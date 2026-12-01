"""Verify Sparking ZERO's immutable timing code before exposing live FPS."""
import re
import runpy
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / 'nxnative/dm/host'
PROFILE = ROOT / 'nxnative/dm/games/010035F022078000'


class SparkingFpsTests(unittest.TestCase):
    def test_policy_matches_registered_cuts(self):
        src = (HOST / 'sparking_fps_policy.h').read_text()
        bid = '764daf48e0d3500e369c1baffa5159d6'
        registered = runpy.run_path(str(PROFILE / 'patches.py'))['CUTS'][bid]
        expected = {o: int.from_bytes(bytes.fromhex(n), 'little')
                    for o, _, n, _ in registered if o != 0x1db9b10}
        actual = {int(o, 16): int(w, 16) for o, w in re.findall(
            r'\{(0x[0-9a-f]+),(0x[0-9a-f]+)\}', src)}
        self.assertEqual(len(actual), 11)
        self.assertEqual(actual, expected)

    def test_complete_patch_required_in_executable_text(self):
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "sparking_fps_policy.h"
int main(void) {
    const size_t n = 0x409527c;
    unsigned char *text = calloc(1,n); assert(text);
    assert(!dm_sparking_fps_verify(DM_SPARKING_FPS_BUILD,text,n,n));
    for (size_t i=0;i<sizeof dm_sparking_fps_words/sizeof dm_sparking_fps_words[0];i++) {
        memcpy(text+dm_sparking_fps_words[i].off,&dm_sparking_fps_words[i].word,4);
    }
    assert(dm_sparking_fps_verify(DM_SPARKING_FPS_BUILD,text,n,n));
    assert(!dm_sparking_fps_verify("wrong",text,n,n));
    assert(!dm_sparking_fps_verify(DM_SPARKING_FPS_BUILD,text,n,n-1));
    assert(!dm_sparking_fps_verify(DM_SPARKING_FPS_BUILD,text,n-1,n));
    for (size_t i=0;i<sizeof dm_sparking_fps_words/sizeof dm_sparking_fps_words[0];i++) {
        text[dm_sparking_fps_words[i].off]^=1;
        assert(!dm_sparking_fps_verify(DM_SPARKING_FPS_BUILD,text,n,n));
        text[dm_sparking_fps_words[i].off]^=1;
    }
    free(text); return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            (p / 'check.c').write_text(harness)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(HOST), str(p / 'check.c'),
                            '-o', str(p / 'check')], check=True)
            subprocess.run([str(p / 'check')], check=True)

    def test_standalone_consumes_signed_asset_before_loading_settings(self):
        src = (ROOT / 'nxnative/dm/android/front_android.c').read_text()
        host = src[src.index('static void host_start_common('):]
        self.assertIn('AAssetManager_open(mgr, "nx2a-fps60"', src)
        self.assertLess(host.index('env_file(p);'), host.index('apply_fps_update(g_act->assetManager);'))
        self.assertLess(host.index('apply_fps_update(g_act->assetManager);'), host.index('settings_load();'))
