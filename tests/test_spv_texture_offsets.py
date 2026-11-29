"""Constant-proven texture offsets without extra samples or control flow."""
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'nxnative/dm/android/tools'))
from spv_builder import instruction as inst
from spv_module import decode, opcode
import spv_texture_offsets


def fixture(form='construct', op=87, mask=None, out_of_range=False):
    # Fragment shader with a combined 2D sampler, constant coordinates, and a
    # sample Offset operand expressed through a copy/construct or a real load.
    code = [inst(17, 1), inst(14, 0, 1), inst(15, 4, 22, 0x6e69616d, 0),
            inst(16, 22, 7), inst(71, 19, 34, 0), inst(71, 19, 33, 0),
            inst(19, 1), inst(22, 2, 32), inst(23, 3, 2, 2), inst(23, 4, 2, 4),
            inst(21, 5, 32, 1), inst(23, 6, 5, 2), inst(25, 7, 2, 1, 0, 0, 0, 1, 0),
            inst(27, 8, 7), inst(32, 9, 0, 8), inst(32, 10, 7, 5), inst(33, 11, 1),
            inst(43, 2, 12, 0), inst(44, 3, 13, 12, 12),
            inst(43, 5, 14, 0xfffffff8), inst(43, 5, 15, 8 if out_of_range else 7),
            inst(44, 6, 16, 14, 15), inst(46, 6, 17), inst(59, 9, 19, 0),
            inst(54, 1, 22, 0, 11), inst(248, 23), inst(59, 10, 24, 7),
            inst(61, 8, 25, 19), inst(83, 5, 26, 14), inst(83, 6, 27, 16)]
    if form == 'dynamic':
        code += [inst(62, 24, 14), inst(61, 5, 28, 24), inst(80, 6, 29, 28, 15)]
    else:
        code += [inst(80, 6, 29, 26, 15)]
    offset = {'construct': 29, 'copy': 27, 'constant': 16, 'null': 17, 'dynamic': 29}[form]
    mask = (16 if op == 87 else 18) if mask is None else mask
    extra = ([12] if mask & 1 else []) + ([12] if mask & 2 else []) + ([13, 13] if mask & 4 else [])
    code += [inst(op, 4, 30, 25, 13, mask, *extra, offset), inst(253), inst(56)]
    words = [0x07230203, 0x10300, 0, 31, 0] + [w for i in code for w in i]
    return struct.pack(f'<{len(words)}I', *words)


class ConstantTextureOffsets(unittest.TestCase):
    def test_proven_offsets_rewrite_single_sample_and_preserve_operands(self):
        for form in ('construct', 'copy', 'constant', 'null'):
            for op, mask in ((87, 16), (87, 17), (88, 18), (88, 20)):
                with self.subTest(form=form, op=op, mask=mask):
                    before = fixture(form, op, mask)
                    after = spv_texture_offsets.lower(before)
                    header, code = decode(after)
                    samples = [i for i in code if 87 <= opcode(i) <= 94]
                    original = next(i for i in decode(before)[1] if opcode(i) == op)
                    self.assertEqual(len(samples), 1)
                    self.assertEqual(samples[0][1:5], original[1:5])
                    self.assertEqual(samples[0][5], mask & ~16 | 8)
                    self.assertEqual(samples[0][6:-1], original[6:-1])
                    literal = next(i for i in code if opcode(i) in (44,46) and i[2] == samples[0][-1])
                    self.assertEqual(literal[1], 6)
                    self.assertEqual(literal[3:], () if form == 'null' else (14, 15))
                    self.assertEqual(sum(opcode(i) == 54 for i in code), 1)
                    self.assertEqual(header[3], 32 if form == 'construct' else 31)
                    self.assertEqual(spv_texture_offsets.lower(after), after)
                    if validator := shutil.which('spirv-val'):
                        with tempfile.TemporaryDirectory() as tmp:
                            path = Path(tmp) / 'offset.spv'
                            path.write_bytes(after)
                            subprocess.run([validator, '--target-env', 'vulkan1.1', path], check=True)

    def test_dynamic_out_of_range_and_already_constant_are_unchanged(self):
        for before in (fixture('dynamic'), fixture(out_of_range=True), fixture('constant', mask=8)):
            self.assertEqual(spv_texture_offsets.lower(before), before)


if __name__ == '__main__':
    unittest.main()
