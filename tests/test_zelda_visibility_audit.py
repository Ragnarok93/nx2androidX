"""Structural acceptance is separate from actual spirv-val and game evidence."""
import struct
import unittest
from devtools.zelda_visibility_audit import inspect_spirv


def ins(op, *args):
    return [(len(args) + 1) << 16 | op, *args]


def module(*extra, include_atomic=True, include_mask=True):
    words = [0x07230203, 0x00010300, 0, 100, 0]
    words += ins(15, 0, 30, 0x6e69616d, 0)
    words += ins(21, 1, 32, 0) + ins(23, 2, 1, 4)
    words += ins(43, 1, 3, 0) + ins(43, 1, 4, 1)
    words += ins(44, 2, 5, 4, 3, 3, 3)
    words += ins(71, 9, 11, 41) + ins(83, 1, 6, 3)
    if include_mask:
        words += ins(83, 2, 7, 5)
    if include_atomic:
        words += ins(234, 1, 8, 10, 4, 3, 4)
    for i in extra:
        words += i
    return struct.pack(f'<{len(words)}I', *words)


class VisibilityAudit(unittest.TestCase):
    def test_singleton_and_atomic_structure(self):
        self.assertEqual(inspect_spirv(module()), {'zero_copies': 1, 'mask_copies': 1, 'atomic_iadds': 1})

    def test_reject_residual_ballot_or_lane_read(self):
        for op in (ins(339, 2, 12, 4, 11), ins(61, 1, 12, 9)):
            with self.subTest(op=op), self.assertRaises(ValueError):
                inspect_spirv(module(op))

    def test_reject_missing_lowering_or_atomic(self):
        for blob in (module(include_atomic=False), module(include_mask=False)):
            with self.assertRaises(ValueError):
                inspect_spirv(blob)

    def test_reject_malformed_instruction(self):
        for blob in (module([0]), module([0xffff0001]), module()[:-1], b'bad'):
            with self.assertRaises(ValueError):
                inspect_spirv(blob)


if __name__ == '__main__':
    unittest.main()
