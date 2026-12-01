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
