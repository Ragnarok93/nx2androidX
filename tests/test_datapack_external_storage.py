"""Companion exports need file bytes, not POSIX metadata on removable storage."""
import errno
import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from porter import datapack


class ExternalStoragePackTests(unittest.TestCase):
    def test_cross_volume_copy_survives_metadata_denial(self):
        with tempfile.TemporaryDirectory() as work:
            src = Path(work) / 'source'
            dst = Path(work) / 'pack' / 'mods' / 'main.patched.bin'
            src.write_bytes(b'compiled module' * 8192)
            with mock.patch.object(datapack.os, 'link', side_effect=OSError(errno.EXDEV, 'different volume')), \
                 mock.patch.object(datapack.os, 'chmod', side_effect=PermissionError(errno.EPERM, 'metadata denied')):
                datapack.link_or_copy(src, dst)
            self.assertEqual(dst.read_bytes(), src.read_bytes())
            self.assertFalse(dst.is_symlink())

    def test_same_volume_keeps_hardlink(self):
        with tempfile.TemporaryDirectory() as work:
            src, dst = Path(work) / 'source', Path(work) / 'target'
            src.write_bytes(b'avoid duplicate storage')
            datapack.link_or_copy(src, dst)
            self.assertTrue(src.samefile(dst))

    def test_copy_failure_still_propagates(self):
        with tempfile.TemporaryDirectory() as work:
            src, dst = Path(work) / 'source', Path(work) / 'target'
            src.write_bytes(b'compiled module')
            with mock.patch.object(datapack.os, 'link', side_effect=OSError(errno.EXDEV, 'different volume')), \
                 mock.patch.object(datapack.shutil, 'copyfile', side_effect=OSError(errno.ENOSPC, 'no space')):
                with self.assertRaises(OSError) as caught:
                    datapack.link_or_copy(src, dst)
            self.assertEqual(caught.exception.errno, errno.ENOSPC)

    def test_in_place_refresh_survives_metadata_denial(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            dst, staging = root / 'Game-data', root / 'Game-data.partial'
            dst.mkdir()
            staging.mkdir()
            manifest = {'title_id': '0000000000000001', 'package': 'org.game', 'version': 'v1'}
            (dst / datapack.MANIFEST).write_text(json.dumps(dict(manifest, version='v0')))
            (staging / datapack.MANIFEST).write_text(json.dumps(manifest))
            (staging / 'env.txt').write_text('DM_LANG=en-US')
            (dst / 'saves').mkdir()
            (dst / 'saves' / 'backup').write_bytes(b'save')
            module, generated = root / 'module', root / 'generated'
            module.write_bytes(b'compiled module')
            generated.write_bytes(b'generated file')
            with mock.patch.object(datapack.os, 'link', side_effect=OSError(errno.EXDEV, 'different volume')), \
                 mock.patch.object(datapack.os, 'chmod', side_effect=PermissionError(errno.EPERM, 'metadata denied')):
                self.assertTrue(datapack.refresh_in_place(dst, staging,
                    {'icon.png': generated, 'mods/main.patched.bin': module}, {'icon.png'}, manifest))
            self.assertEqual((dst / 'mods' / 'main.patched.bin').read_bytes(), module.read_bytes())
            self.assertEqual((dst / 'icon.png').read_bytes(), generated.read_bytes())
            self.assertEqual((dst / 'env.txt').read_text(), 'DM_LANG=en-US')
            self.assertEqual((dst / 'saves' / 'backup').read_bytes(), b'save')
            self.assertEqual(json.loads((dst / datapack.MANIFEST).read_text()), manifest)
            self.assertFalse((dst / ('.' + datapack.MANIFEST + '.previous')).exists())
            self.assertFalse(list(dst.rglob('*.nx2a.partial')))
