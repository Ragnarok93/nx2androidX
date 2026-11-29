"""Registered alternate shader tables must never overwrite the source profile."""
import ast
from pathlib import Path
import shutil
import tempfile
from types import SimpleNamespace
import unittest


ROOT = Path(__file__).resolve().parents[1]


class RegisteredShaderVariantTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        folder = self.root / 'source' / '010035F022078000'
        folder.mkdir(parents=True)
        (folder / 'game.tsv').write_text('version_shaders\tv131072\tv131072\n')
        (folder / 'shader_map.tsv').write_text('original table\n')
        (folder / 'shader_facts.tsv').write_text('original facts\n')
        (folder / 'shader_pairs.tsv').write_text('original pairs\n')
        (folder / 'pso_pairs.tsv').write_text('persistent evidence\n')
        self.original = SimpleNamespace(id=folder.name, dir=folder,
                                        values=lambda key: [['v131072', 'v131072']] if key == 'version_shaders' else [])
        self.env = {'DM_GAME': folder.name, 'J': '2'}
        source = ROOT / 'porter/pipeline.py'
        port = next(n for n in ast.parse(source.read_text(encoding='utf-8')).body
                    if isinstance(n, ast.ClassDef) and n.name == 'Port')
        method = next(n for n in port.body if isinstance(n, ast.FunctionDef) and n.name == 'shaders')
        ns = dict(shutil=shutil, game=SimpleNamespace(Game=lambda p: SimpleNamespace(dir=p)),
                  nsp=SimpleNamespace(rmtree=lambda p: shutil.rmtree(p, ignore_errors=True),
                                      DERIVED_SKIP={'game.tsv', 'shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv', 'patches.py'}))
        exec(compile(ast.Module(body=[method], type_ignores=[]), str(source), 'exec'), ns)
        self.shaders = ns['shaders']
        self.calls = []
        self.port = SimpleNamespace(g=self.original, env=self.env, work=self.root / 'build',
                                    pkg_ver='v131072', derived=False, provisional=False)

        def build_shaders(local_tables=False):
            self.calls.append(local_tables)
            if local_tables:
                self.assertNotEqual(self.port.g.dir, folder)
                self.assertEqual(self.port.env['DM_GAMES_FIRST'], '1')
                self.assertEqual(Path(self.port.env['DM_GAMES_DIR']), self.port.g.dir.parent)
                self.assertTrue((self.port.g.dir / 'game.tsv').is_file())
                self.assertTrue((self.port.g.dir / 'pso_pairs.tsv').is_file())
                self.assertFalse((self.port.g.dir / 'shader_map.tsv').exists())
                (self.port.g.dir / 'shader_map.tsv').write_text('new version\n')
            return 'result'
        self.port.build_shaders = build_shaders

    def test_alternate_uses_private_tables(self):
        self.assertEqual(self.shaders(self.port), 'result')
        self.assertEqual(self.calls, [True])
        self.assertEqual((self.original.dir / 'shader_map.tsv').read_text(), 'original table\n')
        self.assertIs(self.port.g, self.original)
        self.assertIs(self.port.env, self.env)

    def test_base_or_derived_does_not_change_shader_profile(self):
        self.port.pkg_ver = 'v0'
        self.assertEqual(self.shaders(self.port), 'result')
        self.port.pkg_ver, self.port.derived = 'v131072', True
        self.assertEqual(self.shaders(self.port), 'result')
        self.assertEqual(self.calls, [False, False])

    def test_restores_original_on_failure(self):
        def fail(local_tables=False):
            self.assertTrue(local_tables)
            raise RuntimeError('split failed')
        self.port.build_shaders = fail
        with self.assertRaisesRegex(RuntimeError, 'split failed'):
            self.shaders(self.port)
        self.assertIs(self.port.g, self.original)
        self.assertIs(self.port.env, self.env)


if __name__ == '__main__':
    unittest.main()
