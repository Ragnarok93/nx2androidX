"""Exact binary16 register packing in the Android SPIR-V exporter."""
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'nxnative/dm/android/tools'))
from spv_builder import instruction as inst
from spv_module import decode, opcode
import spv_half


def literal(s):
    b = s.encode() + b'\0'
    b += b'\0' * (-len(b) % 4)
    return struct.unpack(f'<{len(b)//4}I', b)


def fixture(pack=True, bad=False):
    code = [inst(17, 1), inst(11, 1, *literal('GLSL.std.450')), inst(14, 0, 1),
            inst(15, 5, 10, *literal('main')), inst(16, 10, 17, 1, 1, 1),
            inst(19, 2), inst(21, 3, 32, 0), inst(22, 4, 32), inst(23, 5, 4, 2),
            inst(33, 6, 2), inst(43, 4, 7, 0x3f800000), inst(43, 4, 8, 0x40000000),
            inst(44, 5, 9, 7, 8), inst(54, 2, 10, 0, 6), inst(248, 11)]
    if pack:
        code.extend((inst(12, 4 if bad else 3, 12, 1, 58, 9), inst(12, 3, 13, 1, 58, 9)))
    code.extend((inst(253), inst(56)))
    words = [0x07230203, 0x10300, 0, 14, 0] + [w for i in code for w in i]
    return struct.pack(f'<{len(words)}I', *words)


def half(bits):
    if bits & 0x7fffffff > 0x7f800000:
        return 0x7e00
    f, = struct.unpack('<f', struct.pack('<I', bits))
    try:
        return struct.unpack('<H', struct.pack('<e', f))[0]
    except OverflowError:
        return 0x7c00 | ((bits >> 16) & 0x8000)


class HalfPacking(unittest.TestCase):
    def test_pack_replaced_by_integer_helper_without_optional_capabilities(self):
        before = fixture()
        after = spv_half.lower(before)
        header, code = decode(after)
        self.assertFalse(any(opcode(i) == 12 and i[4] == 58 for i in code))
        calls = [i for i in code if opcode(i) == 57]
        self.assertEqual([i[2] for i in calls], [12, 13])
        self.assertEqual(calls[0][3], calls[1][3])
        self.assertEqual([i[1] for i in code if opcode(i) == 17], [1])
        self.assertGreater(header[3], 14)
        self.assertEqual(spv_half.lower(after), after)
        if validator := shutil.which('spirv-val'):
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / 'pack.spv'
                path.write_bytes(after)
                subprocess.run([validator, '--target-env', 'vulkan1.1', path], check=True)

    def test_no_pack_is_unchanged_and_bad_signature_rejected(self):
        before = fixture(False)
        self.assertEqual(spv_half.lower(before), before)
        with self.assertRaisesRegex(ValueError, 'signature'):
            spv_half.lower(fixture(bad=True))

    @unittest.skipUnless(os.environ.get('NX2A_TEST_VULKAN'), 'real Vulkan readback')
    def test_vulkan_exact_half_pack_readback(self):
        source = '''#version 450
layout(local_size_x=1) in;
layout(set=0,binding=1,std140) uniform Inputs { uvec4 padding[64]; uvec4 bits; } inputs;
layout(set=0,binding=2,std430) buffer Outputs { uint result[]; } outputs;
void main() {
    vec3 x = uintBitsToFloat(inputs.bits.xyz);
    outputs.result[0] = packHalf2x16(x.xy);
    outputs.result[1] = packHalf2x16(x.yx);
    outputs.result[2] = packHalf2x16(x.zx);
}
'''
        values = [0, 0x80000000, 1, 0x80000001, 0x33000000, 0x33000001, 0x32ffffff,
                  0x33800000, 0x387fc000, 0x387fe000, 0x38800000, 0x3f801000, 0x3f803000,
                  0x477fe000, 0x477fefff, 0x477ff000, 0x7f7fffff, 0x7f800000, 0xff800000,
                  0x7fc01234, 0xffc01234, 0x7f800001, 0xff800001]
        values += [v ^ 0x80000000 for v in values]
        rows = [(v, values[(i+1) % len(values)], values[(i+7) % len(values)])
                for i, v in enumerate(values)]
        rng = random.Random(940650)
        rows += [tuple(rng.getrandbits(32) for _ in range(3)) for _ in range(512)]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            shader, spv, exe = root / 'pack.comp', root / 'pack.spv', root / 'readback'
            shader.write_text(source)
            subprocess.run(['glslc', '--target-env=vulkan1.1', shader, '-o', spv], check=True)
            original = spv.read_bytes()
            self.assertTrue(any(opcode(i) == 12 and i[4] == 58 for i in decode(original)[1]))
            spv.write_bytes(spv_half.lower(original))
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', spv], check=True)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            ROOT / 'tests/vk_maxwell_rounding.c', '-lvulkan', '-o', exe], check=True)
            result = subprocess.run([exe, spv], input=b''.join(struct.pack('<3I', *r) for r in rows),
                                    capture_output=True, check=True, timeout=90)
            self.assertNotIn(b'Validation Error', result.stderr)
            actual = list(struct.iter_unpack('<3I', result.stdout))
            self.assertEqual(len(actual), len(rows))
            for row, got in zip(rows, actual, strict=True):
                a, b, c = map(half, row)
                with self.subTest(bits=tuple(map(hex, row))):
                    self.assertEqual(got, (a | b << 16, b | a << 16, c | a << 16))


if __name__ == '__main__':
    unittest.main()
