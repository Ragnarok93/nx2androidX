"""Regression coverage for bounded, atomic shader export."""
import errno
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'nxnative/dm/android/tools'))
import dmsv


class Stream(unittest.TestCase):
    def test_releases_source_before_next_entry_and_preserves_sorted_index(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder); target = root / 'bundle'
            def entries():
                for key in (9, 2, 7):
                    source = root / 'shader.spv'
                    source.write_bytes(bytes([key]) * 4096)
                    yield key, 0, source, b'reflection'
                    source.unlink()
                    self.assertFalse(any(root.glob('.dmsv-*/payload.bin')))
            dmsv.write_stream(target, entries(), 4, level=0)
            with dmsv.Bundle(target) as b:
                self.assertEqual([e[0] for e in b.entries], [2, 7, 9])
                for e in b.entries:
                    self.assertEqual(b.spv(e), bytes([e[0]]) * 4096)
                    self.assertEqual(b.refl(e), b'reflection')
            self.assertEqual(set(root.iterdir()), {target})

    def test_enospc_preserves_old_and_removes_staging(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder); target = root / 'bundle'; target.write_bytes(b'old')
            def entries():
                yield 1, 0, b'one', b'reflection'
                raise OSError(errno.ENOSPC, 'injected full disk')
            with self.assertRaises(OSError) as cm:
                dmsv.write_stream(target, entries(), 2, level=0)
            self.assertEqual(cm.exception.errno, errno.ENOSPC)
            self.assertEqual(target.read_bytes(), b'old')
            self.assertEqual(set(root.iterdir()), {target})

    def test_readback_corruption_prevents_publication(self):
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / 'bundle'; target.write_bytes(b'old')
            with mock.patch.object(dmsv.Bundle, 'spv', return_value=b'wrong'):
                with self.assertRaises(ValueError):
                    dmsv.write_stream(target, iter([(1, 0, b'one', b'reflection')]), 1, level=0)
            self.assertEqual(target.read_bytes(), b'old')

    def test_reserve_prevents_publication(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder); target = root / 'bundle'; target.write_bytes(b'old')
            with mock.patch('shutil.disk_usage', return_value=type('Usage', (), {'free': 64})()):
                with self.assertRaises(OSError) as cm:
                    dmsv.write_stream(target, iter([(1, 0, b'one', b'reflection')]), 1, level=0, reserve=128)
            self.assertEqual(cm.exception.errno, errno.ENOSPC)
            self.assertEqual(target.read_bytes(), b'old')
            self.assertEqual(set(root.iterdir()), {target})

    @unittest.skipUnless(dmsv.zstd_mod(), 'zstd unavailable')
    def test_compressed_stream_round_trip(self):
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / 'bundle'
            source = b'compressible shader' * 4096
            ver, raw, stored = dmsv.write_stream(target, iter([(5, 1, source, b'refl')]), 1)
            self.assertEqual((ver, raw), (2, len(source)))
            self.assertLess(stored, raw)
            with dmsv.Bundle(target) as b:
                self.assertEqual(b.spv(b.entries[0]), source)
                self.assertEqual(b.refl(b.entries[0]), b'refl')
