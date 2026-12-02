"""Regression coverage for interrupted companion staging."""
import errno
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock
from porter import datapack


class DataPackRetryTests(unittest.TestCase):
    def test_failed_copy_keeps_completed_files_and_retry_does_not_recopy(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            romfs = root / 'source'
            romfs.mkdir()
            for name in ('a', 'b', 'c'):
                (romfs / name).write_bytes(name.encode() * 8192)
            dst = root / 'Game-data'
            profile = SimpleNamespace(package='org.game', id='0000000000000001', name='Game',
                                      env=[], settings={}, requires=[], status='playable', graphics='nvn', lan=False)
            params = dict(profile=profile, version='v0', display='1.0', patched=None,
                          romfs=romfs, shaders=None, pack_base='.')
            partial = dst.with_name(dst.name + '.partial')
            real_copy = datapack.shutil.copyfile
            def interrupted(src, target, *args, **kwargs):
                if Path(src).name == 'b':
                    raise OSError(errno.ENOSPC, 'no space')
                return real_copy(src, target, *args, **kwargs)
            with mock.patch.object(datapack.os, 'link', side_effect=OSError(errno.EXDEV, 'cross-device')), \
                 mock.patch.object(datapack.shutil, 'copyfile', side_effect=interrupted):
                with self.assertRaises(OSError):
                    datapack.build(dst, **params)
            self.assertFalse((dst / datapack.MANIFEST).exists())
            self.assertEqual((partial / 'RomFS/a').read_bytes(), (romfs / 'a').read_bytes())
            def retry_copy(src, target, *args, **kwargs):
                self.assertNotEqual(Path(src).name, 'a', 'completed file must not be copied again')
                return real_copy(src, target, *args, **kwargs)
            progress = []
            with mock.patch.object(datapack.os, 'link', side_effect=OSError(errno.EXDEV, 'cross-device')), \
                 mock.patch.object(datapack.shutil, 'copyfile', side_effect=retry_copy):
                datapack.build(dst, progress=progress.append, **params)
            self.assertTrue((dst / datapack.MANIFEST).is_file())
            self.assertFalse(partial.exists())
            for name in ('a', 'b', 'c'):
                self.assertEqual((dst / 'RomFS' / name).read_bytes(), (romfs / name).read_bytes())
            self.assertTrue(any('staging assets' in line for line in progress))

    def test_retry_repairs_same_size_corrupt_file_and_removes_stale_file(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            romfs = root / 'source'
            romfs.mkdir()
            (romfs / 'game').write_bytes(b'good')
            dst = root / 'Game-data'
            partial = dst.with_name(dst.name + '.partial')
            (partial / 'RomFS').mkdir(parents=True)
            (partial / 'RomFS/game').write_bytes(b'bad!')
            (partial / 'RomFS/stale').write_bytes(b'stale')
            profile = SimpleNamespace(package='org.game', id='0000000000000001', name='Game',
                                      env=[], settings={}, requires=[], status='playable', graphics='nvn', lan=False)
            datapack.build(dst, profile=profile, version='v0', display='1.0', patched=None,
                           romfs=romfs, shaders=None, pack_base='.')
            self.assertEqual((dst / 'RomFS/game').read_bytes(), b'good')
            self.assertFalse((dst / 'RomFS/stale').exists())
