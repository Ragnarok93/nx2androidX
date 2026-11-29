"""Legacy compression must match the executable's decoder, and remain local."""
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'nxnative/dm/gfx/tools'))
from porter import pipeline
import uepak

class LegacyLZ5(unittest.TestCase):
    def test_only_lz5_external_blocks_are_admitted(self):
        def pak(methods):
            return types.SimpleNamespace(files={str(i): {'method': m} for i, m in enumerate(methods)}, f=Mock())
        p = pak(['', 'Zlib', 'LZ5'])
        with patch.object(uepak, 'Pak', return_value=p):
            self.assertTrue(uepak.legacy_lz5_only(['a.pak']))
            p.f.close.assert_called_once()
        for methods in (['Zlib'], ['LZ5', 'Custom'], ['Oodle']):
            with patch.object(uepak, 'Pak', return_value=pak(methods)):
                self.assertFalse(uepak.legacy_lz5_only(['a.pak']))
        with patch.object(uepak, 'Pak', side_effect=ValueError('bad index')):
            self.assertFalse(uepak.legacy_lz5_only(['a.pak']))
        self.assertFalse(uepak.legacy_lz5_only([]))

    def port(self, root):
        p = object.__new__(pipeline.Port)
        p.game = root / 'game'; p.work = root
        p.g = types.SimpleNamespace(words=lambda k: ['main', 'sdk'])
        p.app_name = 'fixture'; p.lost = []
        p.patched = root / 'patched'
        p.oodle_host_path = root / 'dmhost'; p.oodle_host_path.touch()
        return p

    def sources(self, lz5, mixed=False):
        return dict(graphics=('nvn', ''), oodle_packs=(False, ''),
                    ue_decode=(mixed, 'other codec'), ue_inline=(False, ''),
                    ue_legacy=(True, 'legacy decoder needed'),
                    ue_lz5=(lz5, 'LZ5 export and archive'), glslc_capture=(False, ''))

    def test_local_streaming_and_isolated_save(self):
        with tempfile.TemporaryDirectory() as t:
            p = self.port(Path(t))
            with patch.object(pipeline.profile_guess, 'build_sources', return_value=self.sources(True)), patch.object(pipeline, 'on_android', return_value=True):
                p.check_graphics()
            self.assertTrue(p.ue_lz5)
            self.assertTrue(p.ue_inline_why)
            env = p.device_ue_inline()
            self.assertEqual(env['J'], '1')
            self.assertEqual(env['DM_ROMFS'], str(p.game / 'RomFS'))
            self.assertEqual(env['DM_SAVE'], str(p.work / 'tmp/lz5-host/save'))
            self.assertTrue(Path(env['DM_SAVE']).is_dir())

    def test_unknown_remote_mixed_and_unregistered_are_refused(self):
        for lz5, local, mixed, lost in ((False, True, False, []),
                                       (True, False, False, []),
                                       (True, True, True, []),
                                       (True, True, False, ['unregistered main'])):
            with self.subTest(lz5=lz5, local=local, mixed=mixed, lost=lost), tempfile.TemporaryDirectory() as t:
                p = self.port(Path(t)); p.lost = lost
                if lost: p.g.builds = lambda: {'v0': {'main': 'known'}}
                with patch.object(pipeline.profile_guess, 'build_sources', return_value=self.sources(lz5, mixed)), patch.object(pipeline, 'on_android', return_value=local):
                    with self.assertRaises(pipeline.BuildError): p.check_graphics()
