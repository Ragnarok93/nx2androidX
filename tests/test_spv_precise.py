"""Verify numeric min/max and saturation lowering for exported Vulkan shaders."""
import math
import os
from pathlib import Path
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
import spv_precise


def literal(s):
    b = s.encode() + b'\0'
    b += b'\0' * (-len(b) % 4)
    return struct.unpack(f'<{len(b)//4}I', b)


def fixture(affected=True):
    code = [inst(17, 1), inst(11, 1, *literal('GLSL.std.450')), inst(14, 0, 1),
            inst(15, 5, 10, *literal('main')), inst(16, 10, 17, 1, 1, 1),
            inst(19, 2), inst(22, 4, 32), inst(33, 6, 2),
            inst(43, 4, 7, 0), inst(43, 4, 8, 0x3f800000),
            inst(43, 4, 9, 0x7fc00000), inst(54, 2, 10, 0, 6), inst(248, 11)]
    if affected:
        code += [inst(12, 4, 12, 1, 37, 9, 8), inst(12, 4, 13, 1, 40, 8, 9),
                 inst(12, 4, 14, 1, 43, 9, 7, 8)]
    code += [inst(253), inst(56)]
    words = [0x07230203, 0x10300, 0, 15, 0] + [w for i in code for w in i]
    return struct.pack(f'<{len(words)}I', *words)


def number(bits):
    return struct.unpack('<f', struct.pack('<I', bits))[0]


def numeric(a, b, op):
    if math.isnan(a):
        return b
    if math.isnan(b):
        return a
    return op(a, b)


class PreciseNumericOps(unittest.TestCase):
    def test_min_max_and_constant_clamp_lowered_with_nan_guards(self):
        before = fixture()
        after = spv_precise.lower(before)
        header, code = decode(after)
        self.assertGreater(header[3], 15)
        self.assertEqual([(i[2], i[4]) for i in code if opcode(i) == 12],
                         [(12, 79), (13, 80), (14, 81)])
        self.assertEqual(sum(opcode(i) == 156 for i in code), 3)
        self.assertEqual(sum(opcode(i) == 169 for i in code), 3)
        self.assertEqual(spv_precise.lower(after), after)
        if validator := shutil.which('spirv-val'):
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / 'precise.spv'
                path.write_bytes(after)
                subprocess.run([validator, '--target-env', 'vulkan1.1', path], check=True)

    def test_unaffected_module_unchanged(self):
        before = fixture(False)
        self.assertEqual(spv_precise.lower(before), before)

    @unittest.skipUnless(os.environ.get('NX2A_TEST_VULKAN'), 'real Vulkan readback')
    def test_scalar_vector_and_dynamic_clamp_readback(self):
        header = '''#version 450
layout(local_size_x=1) in;
layout(set=0,binding=1,std140) uniform Inputs { uvec4 padding[64]; uvec4 bits; } inputs;
layout(set=0,binding=2,std430) buffer Outputs { uint result[]; } outputs;
void main() {
    vec3 x = uintBitsToFloat(inputs.bits.xyz);
'''
        bodies = {
            'scalar': 'vec3 y=vec3(min(x.x,x.y),max(x.x,x.y),clamp(x.x,0.0,1.0));',
            'vector': 'vec3 y=clamp(x, vec3(0.0), vec3(1.0));',
            'dynamic': 'vec3 y=vec3(clamp(x.x,x.y,x.z),min(x.y,x.z),max(x.y,x.z));',
        }
        tail = '''
    for (int i=0; i<3; ++i) outputs.result[i]=floatBitsToUint(y[i]);
}
'''
        vals = [0x7fc12345, 0xffc12345, 0x7f800001, 0xff800001,
                0x7f800000, 0xff800000, 0, 0x80000000, 0xbf800000,
                0x3f000000, 0x3f800000, 0x40000000]
        rows = [(a,b,0x40000000) for a in vals for b in vals]
        # For dynamic clamp use ordered numeric bounds, or a NaN bound.
        dynrows = [(a,b,c) for a in vals for b in vals for c in vals
                   if math.isnan(number(b)) or math.isnan(number(c)) or number(b) <= number(c)]
        def expected(name, row):
            a,b,c = map(number, row)
            sat = lambda x: min(numeric(x, 0.0, max), 1.0)
            if name == 'scalar':
                return numeric(a,b,min), numeric(a,b,max), sat(a)
            if name == 'vector':
                return tuple(map(sat, (a,b,c)))
            return numeric(numeric(a,b,max),c,min), numeric(b,c,min), numeric(b,c,max)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exe = root / 'readback'
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            ROOT / 'tests/vk_maxwell_rounding.c', '-lvulkan', '-o', exe], check=True)
            for name, body in bodies.items():
                shader, spv = root / (name+'.comp'), root / (name+'.spv')
                shader.write_text(header + body + tail)
                subprocess.run(['glslc', '--target-env=vulkan1.1', shader, '-o', spv], check=True)
                original = spv.read_bytes()
                lowered = spv_precise.lower(original)
                self.assertNotEqual(lowered, original)
                spv.write_bytes(lowered)
                subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', spv], check=True)
                inputs = dynrows if name == 'dynamic' else rows
                result = subprocess.run([exe, spv], input=b''.join(struct.pack('<3I', *r) for r in inputs),
                                        capture_output=True, check=True, timeout=90)
                self.assertNotIn(b'Validation Error', result.stderr)
                actual = list(struct.iter_unpack('<3I', result.stdout))
                self.assertEqual(len(actual), len(inputs))
                for row, got in zip(inputs, actual, strict=True):
                    with self.subTest(shader=name, bits=tuple(map(hex,row))):
                        for want, word in zip(expected(name, row), got, strict=True):
                            # Both NaN operands have an unspecified payload;
                            # numeric min/max also need not choose a zero sign.
                            if math.isnan(want):
                                self.assertTrue(math.isnan(number(word)))
                            else:
                                self.assertEqual(number(word), want)


if __name__ == '__main__':
    unittest.main()
