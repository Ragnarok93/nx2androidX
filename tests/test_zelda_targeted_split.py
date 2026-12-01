"""The targeted split must never omit unknown versions or silently accept missing paths."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'))
from shader_targeted import targeted_sources


class ZeldaTargetedSplit(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.rom = self.root / 'RomFS'
        self.rom.mkdir()
        self.main = self.root / 'main'
        self.main.write_bytes(b'NSO0' + bytes(60) + bytes.fromhex('277178b7dba1b6d4949a84778d4abc58'))
        self.list = self.root / 'shader_files.tsv'
        self.list.write_text('# evidence\nShader/b.zs\nShader/A.zs\n', encoding='utf-8')
        (self.rom / 'Shader').mkdir()
        for name in ('b.zs', 'A.zs', 'unused.zs'):
            (self.rom / 'Shader' / name).touch()

    def select(self, title='0100F2C0115B6000'):
        return targeted_sources(self.rom, self.main, self.list, title)

    def test_order_matches_full_scan_and_excludes_unlisted(self):
        self.assertEqual(self.select(), [(str(self.rom / 'Shader/A.zs'), 'Shader/A.zs'),
                                         (str(self.rom / 'Shader/b.zs'), 'Shader/b.zs')])

    def test_unknown_title_and_build_fall_back(self):
        self.assertIsNone(self.select('01007EF00011E000'))
        self.main.write_bytes(b'NSO0' + bytes(76))
        self.assertIsNone(self.select())

    def test_botw_190_uses_inventory_but_160_is_not_registered(self):
        self.main.write_bytes(b'NSO0' + bytes(60) + bytes.fromhex('cd57b23fa4bbad65803d9788c01821ee'))
        self.assertEqual(self.select('01007EF00011E000'),
                         [(str(self.rom / 'Shader/A.zs'), 'Shader/A.zs'),
                          (str(self.rom / 'Shader/b.zs'), 'Shader/b.zs')])
        self.assertIsNone(self.select())
        self.main.write_bytes(b'NSO0' + bytes(60) + bytes.fromhex('8e9978d50bdd20b4c8395a106c27ffde'))
        self.assertIsNone(self.select('01007EF00011E000'))

    def test_missing_file_falls_back(self):
        (self.rom / 'Shader/b.zs').unlink()
        self.assertIsNone(self.select())

    def test_reject_unsafe_duplicate_or_empty_lists(self):
        for value in ('../outside\n', '/absolute\n', 'Shader\\b.zs\n',
                      'Shader/b.zs\nShader/b.zs\n', '# empty\n', 'Shader//b.zs\n'):
            with self.subTest(value=value):
                self.list.write_text(value, encoding='utf-8')
                self.assertIsNone(self.select())

    def test_symlink_outside_romfs_falls_back(self):
        (self.rom / 'Shader/b.zs').unlink()
        (self.root / 'outside').touch()
        try:
            (self.rom / 'Shader/b.zs').symlink_to(self.root / 'outside')
        except OSError:
            self.skipTest('symlink not available')
        self.assertIsNone(self.select())
