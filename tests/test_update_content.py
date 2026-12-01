import tempfile
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace

from porter.update_content import parse_aoc_metadata, merge_previous_aoc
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
