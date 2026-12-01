import tempfile
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace

from porter.update_content import parse_aoc_metadata, merge_previous_aoc, stage_tree
from porter.upstream import BuildError


class AddOnUpdateTests(unittest.TestCase):
    app = 0x0100000000010000

    def test_metadata_matches_parent_and_required_version(self):
        log = 'aoc 0100000000011001 0 0100000000010000 65536'
        self.assertEqual(parse_aoc_metadata(log, self.app, 65536), [(self.app + 4097, 0)])
        with self.assertRaisesRegex(BuildError, 'requires game version'):
            parse_aoc_metadata(log, self.app, 0)
        with self.assertRaisesRegex(BuildError, 'another game'):
            parse_aoc_metadata(log, self.app + 0x2000, 65536)
        with self.assertRaisesRegex(BuildError, 'Duplicate'):
            parse_aoc_metadata(log + '\n' + log, self.app, 65536)

    def test_merge_retains_existing_bytes_and_new_addon(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            inner = root / 'data.zip'
            with zipfile.ZipFile(inner, 'w') as z:
                z.writestr('aoc/1/old.txt', b'old')
            apk = root / 'game.apk'
            with zipfile.ZipFile(apk, 'w', compression=zipfile.ZIP_STORED) as z:
                z.write(inner, 'assets/nx2a-data.zip')
            new = root / 'new'
            (new / '2').mkdir(parents=True)
            (new / '2' / 'new.txt').write_bytes(b'new')
            request = SimpleNamespace(old_apk=apk, old_data=None, old_dlc=(1,))
            merged = merge_previous_aoc(request, new, root / 'merged')
            self.assertEqual((merged / '1' / 'old.txt').read_bytes(), b'old')
            self.assertEqual((merged / '2' / 'new.txt').read_bytes(), b'new')
            self.assertFalse((new / '1').exists())
            self.assertEqual((new / '2' / 'new.txt').read_bytes(), b'new')

    def test_refuses_duplicate_installed_addon(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            (root / 'new' / '1').mkdir(parents=True)
            request = SimpleNamespace(old_apk=root / 'missing.apk', old_data=None, old_dlc=(1,))
            with self.assertRaisesRegex(BuildError, 'conflicts'):
                merge_previous_aoc(request, root / 'new', root / 'merged')

    def test_staging_preserves_empty_dirs_and_fallback_copies_after_rename(self):
        from unittest.mock import patch
        from porter.datapack import write_embedded_zip
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            (root / 'source' / '1').mkdir(parents=True)
            (root / 'source' / '2').mkdir()
            (root / 'source' / '2' / 'file').write_bytes(b'payload')
            with patch('porter.update_content.os.link', side_effect=OSError('links denied')):
                stage_tree(root / 'source', root / 'temp' / 'aoc')
            (root / 'temp').rename(root / 'pack')
            self.assertTrue((root / 'pack' / 'aoc' / '1').is_dir())
            self.assertEqual((root / 'pack' / 'aoc' / '2' / 'file').read_bytes(), b'payload')
            write_embedded_zip(root / 'pack', root / 'pack.zip', 1 << 20)
            with zipfile.ZipFile(root / 'pack.zip') as z:
                self.assertIn('aoc/1/', z.namelist())

    def test_shader_extension_rejects_missing_or_changed_base_keys(self):
        from porter.upstream import nsp
        header = b'package\tindex\tstage\tdm_ctl_sha16\tsource\n'
        original = header + b'a.bin\t0\tpixel\t0123456789abcdef\tbase\n'
        added = original + b'a.bin\t1\tcompute\tfedcba9876543210\tdlc\n'
        self.assertEqual(nsp.verify_shader_map_identity(original, added, allow_additions=True), 1)
        with self.assertRaises(BuildError):
            nsp.verify_shader_map_identity(original, added)
        with self.assertRaises(BuildError):
            nsp.verify_shader_map_identity(original, added.replace(b'pixel', b'vertex'), allow_additions=True)
