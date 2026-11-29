"""Offline capture admission: no game boot and no unverified shader input."""
import struct
import tempfile
import unittest
from pathlib import Path
from porter import glslc_inputs

# Known FNV-1a64 names for two complete synthetic GLSLC outputs. No real game data.
A = bytes.fromhex('91688619') + bytes(64) + struct.pack('<I', 76) + b'ABCD'
B = bytes.fromhex('91688619') + bytes(64) + struct.pack('<I', 76) + b'EFGH'
AN = '75ee6280b5cfc869.glslc'
BN = '27e29aa46ef9c3c1.glslc'


class OfflineCapture(unittest.TestCase):
    def test_exact_profile_set_and_content(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp) / 'glslc_capture'
            directory.mkdir()
            (directory / AN).write_bytes(A)
            (directory / BN).write_bytes(B)
            receipt = glslc_inputs.verify(directory, {AN, BN})
            self.assertEqual([x[0] for x in receipt], sorted([AN, BN]))
            self.assertEqual([x[1] for x in receipt], [76, 76])
            self.assertTrue(all(len(x[2]) == 64 for x in receipt))
            for expected in ({AN}, {AN, BN, '0000000000000000.glslc'}, set()):
                with self.subTest(expected=expected), self.assertRaises(ValueError):
                    glslc_inputs.verify(directory, expected)
            (directory / AN).write_bytes(B)
            with self.assertRaisesRegex(ValueError, 'hash'):
                glslc_inputs.verify(directory, {AN, BN})
            (directory / AN).write_bytes(A[:-1])
            with self.assertRaisesRegex(ValueError, 'length'):
                glslc_inputs.verify(directory, {AN, BN})
            (directory / AN).unlink()
            (directory / AN).symlink_to(directory / BN)
            with self.assertRaisesRegex(ValueError, 'regular'):
                glslc_inputs.verify(directory, {AN, BN})

    def test_missing_or_untrusted_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp) / 'absent'
            with self.assertRaises(ValueError):
                glslc_inputs.verify(d, {AN})
            target = Path(tmp) / 'actual'
            target.mkdir()
            d.symlink_to(target, target_is_directory=True)
            with self.assertRaises(ValueError):
                glslc_inputs.verify(d, {AN})


if __name__ == '__main__':
    unittest.main()
