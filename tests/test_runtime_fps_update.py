import tempfile
import unittest
from pathlib import Path

from porter.upgrade_apk import runtime_fps_mode
from porter.upstream import BuildError


class RuntimeFpsUpdateTests(unittest.TestCase):
    def test_modes_are_bound_to_registered_module_identity(self):
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            manifest = {'title_id': '0100606026F12000', 'version': 'v65536'}
            modules = [{'build_id': 'abcd'}]
            for key, expected in [('fps_target', 'target-display'), ('fps_ceiling', 'ceiling')]:
                (profile / 'game.tsv').write_text('build\tv65536\t1.0.1\tmain=abcd\n' + key + '\t60\n')
                self.assertEqual(runtime_fps_mode(profile, manifest, modules), expected)
                with self.assertRaisesRegex(BuildError, 'matching rewritten'):
                    runtime_fps_mode(profile, manifest, [{'build_id': 'wrong'}])
            (profile / 'game.tsv').write_text('build\tv65536\t1.0.1\tmain=abcd\n')
            with self.assertRaisesRegex(BuildError, 'No built-in'):
                runtime_fps_mode(profile, manifest, modules)
            with self.assertRaisesRegex(BuildError, 'registered executable'):
                runtime_fps_mode(profile, dict(manifest, version='v0'), modules)

    def test_sparking_requires_all_timing_cuts(self):
        from porter import host
        profile = Path(__file__).resolve().parents[1] / 'nxnative/dm/games/010035F022078000'
        build = '764daf48e0d3500e369c1baffa5159d6'
        manifest = {'title_id': profile.name, 'version': 'v0'}
        cuts = [(o, old, new) for o, old, new, why in host._tables(profile / 'patches.py')['CUTS'][build]]
        modules = [{'build_id': build, 'cuts': cuts},
                   {'build_id': 'c781dd63daf0ddcdb9975da50a198f93'},
                   {'build_id': '2aef2cffb104ee7c9e212fd2f4c731e9'}]
        self.assertEqual(runtime_fps_mode(profile, manifest, modules), 'target')
        for i in range(11):
            modules[0]['cuts'] = cuts[:i] + cuts[i+1:]
            with self.assertRaisesRegex(BuildError, 'eleven'):
                runtime_fps_mode(profile, manifest, modules)
        modules[0] = {'build_id': '7b53433fa04477fc8a540bd80d5ce665', 'cuts': []}
        with self.assertRaisesRegex(BuildError, 'base v0'):
            runtime_fps_mode(profile, dict(manifest, version='v131072'), modules)
