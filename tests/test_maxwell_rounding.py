"""Verify directed Maxwell arithmetic through the production Vulkan translator."""
from fractions import Fraction
import json
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile
import unittest

from test_maxwell_prmt import EXIT, PROJECT, ROOT, code


def ldc(register, byte_offset, wide=False):
    return (0xef90 | (5 if wide else 4)) << 48 | byte_offset << 20 | 255 << 8 | 7 << 16 | register


def stg(register, byte_offset):
    return 0xeedc << 48 | 1 << 45 | byte_offset << 20 | 8 << 8 | 7 << 16 | register


def arithmetic(op, mode, scale=0, ftz=False):
    registers = 4 | 1 << 8 | 7 << 16 | 2 << 20
    if op == 'add':
        return 0x5c58 << 48 | int(ftz) << 44 | mode << 39 | registers
    if op == 'mul':
        return 0x5c68 << 48 | int(ftz) << 44 | scale << 41 | mode << 39 | registers
    return 0x5980 << 48 | int(ftz) << 53 | mode << 51 | 3 << 39 | registers


def shader(op, scale=0, ftz=False, modes=(1, 2, 3)):
    instructions = [ldc(8, 0x310, wide=True)]
    instructions.extend(ldc(r, 0x400 + (r - 1) * 4) for r in (1, 2, 3))
    for index, mode in enumerate(modes):
        instructions.extend((arithmetic(op, mode, scale, ftz), stg(4, index * 4)))
    return code(*instructions, EXIT)


def ldc_offsets():
    def offset(reg, base, displacement):
        return (ldc(reg, displacement & 0xffff) & ~(255 << 8)) | base << 8

    mov_base = 0x0100 << 48 | 0x100 << 20 | 7 << 16 | 15 << 12 | 7
    return code(ldc(8, 0x310, wide=True), mov_base,
                ldc(4, 0x8448), stg(4, 0),
                offset(4, 7, -0x40), stg(4, 4),
                offset(4, 7, -0x104), stg(4, 8), EXIT)


def operations(blob):
    words = struct.unpack(f'<{len(blob) // 4}I', blob)
    i = 5
    while i < len(words):
        count, opcode = words[i] >> 16, words[i] & 0xffff
        if not count:
            raise ValueError('invalid SPIR-V word count')
        yield opcode, words[i + 1:i + count]
        i += count


def exact(bits):
    value, = struct.unpack('<f', struct.pack('<I', bits))
    return Fraction(value)


def model(op, bits, mode, scale, ftz):
    def flush(value):
        return value & 0x80000000 if ftz and value & 0x7fffffff < 0x00800000 else value

    a, b, c = map(flush, bits)
    x, y, z = map(exact, (a, b, c))
    if op == 'add':
        value, signs = x + y, (a >> 31, b >> 31)
    elif op == 'mul':
        value, signs = x * y * Fraction(2) ** scale, ((a ^ b) >> 31,) * 2
    else:
        value, signs = x * y + z, ((a ^ b) >> 31, c >> 31)
    if not value:
        return ((signs[0] if signs[0] == signs[1] else int(mode == 1)) << 31)

    negative = value < 0
    value = abs(value)
    outward = mode == (1 if negative else 2)
    sign = int(negative) << 31
    if value > exact(0x7f7fffff):
        return sign | (0x7f800000 if outward else 0x7f7fffff)
    lower, upper = 0, 0x7f7fffff
    while lower < upper:
        mid = (lower + upper + 1) // 2
        if exact(mid) <= value:
            lower = mid
        else:
            upper = mid - 1
    return flush(sign | (lower + int(outward and exact(lower) != value)))


VARIANTS = {
    'add': ('add', 0, 0, False),
    'mul': ('mul', 0, 0, False),
    'fma': ('fma', 0, 0, False),
    'mul_d2': ('mul', 1, -1, False),
    'mul_m8': ('mul', 4, 3, False),
    'add_ftz': ('add', 0, 0, True),
    'mul_ftz': ('mul', 0, 0, True),
    'fma_ftz': ('fma', 0, 0, True),
}


@unittest.skipUnless(shutil.which('dotnet'), '.NET SDK required')
class MaxwellDirectedRounding(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix='nx_maxwell_rounding_')
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        build = cls.work / 'tool'
        result = subprocess.run(['dotnet', 'build', str(PROJECT), '-c', 'Release', '-o', str(build)],
                                cwd=ROOT, capture_output=True, text=True, timeout=300)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        jobs = []
        for key, (op, scale, _, ftz) in VARIANTS.items():
            path = cls.work / (key + '.bin')
            path.write_bytes(shader(op, scale, ftz))
            jobs.append(dict(key=key, stage='cs', code=str(path), tex={}, img={}, attr={}, fout={}, local=[1, 1, 1]))
        for op in ('add', 'mul', 'fma'):
            path = cls.work / f'{op}_rn.bin'
            path.write_bytes(shader(op, modes=(0,)))
            jobs.append(dict(jobs[0], key=f'{op}_rn', code=str(path)))
        path = cls.work / 'ldc.bin'
        path.write_bytes(ldc_offsets())
        jobs.append(dict(jobs[0], key='ldc', code=str(path)))
        manifest = cls.work / 'jobs.json'
        manifest.write_text(json.dumps(jobs))
        result = subprocess.run(['dotnet', str(build / 'dmsh_xlate.dll'), str(manifest), str(cls.work)],
                                capture_output=True, text=True, timeout=90)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)

    def test_live_directed_operations_are_valid_and_do_not_change_rn(self):
        validator = shutil.which('spirv-val')
        for path in sorted(self.work.glob('*.spv')):
            with self.subTest(shader=path.stem):
                resource = json.loads(path.with_suffix('.res.json').read_text())
                self.assertEqual(resource['notes'], [])
                self.assertEqual(resource['cbufs'], [dict(binding=1, slot=0)])
                self.assertEqual(resource['sbufs'], [dict(binding=2, slot=0, cb_slot=0, cb_offset=196, flags=1)])
                ops = list(operations(path.read_bytes()))
                self.assertEqual(any(op == 12 and words[3] == 75 for op, words in ops),
                                 path.stem in VARIANTS)  # GLSL.std.450 FindUMsb
                self.assertFalse(any(op == 17 and words == (11,) for op, words in ops))  # Int64
                if validator:
                    subprocess.run([validator, '--target-env', 'vulkan1.3', path], check=True)
        self.assertEqual(len(list(self.work.glob('*.spv'))), len(VARIANTS) + 4)

    @unittest.skipUnless(os.environ.get('NX2A_TEST_VULKAN'), 'set NX2A_TEST_VULKAN for the real Vulkan numerical test')
    def test_numerical_gpu_readback(self):
        exe = self.work / 'rounding'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        ROOT / 'tests/vk_maxwell_rounding.c', '-lvulkan', '-o', exe], check=True)
        rows = [
            (0x3f800000, 0x33800000, 0xbf800000),  # halfway
            (0xbf800000, 0xb3800000, 0xbf800000),
            (0x3f800000, 1, 0x80000001),          # sticky bits at large exponent gaps
            (0x3f800000, 0x80000001, 0x80000001),
            (0x80000000, 0, 0),                   # signed zero combinations
            (0x80000000, 0x80000000, 0x80000000),
            (0x3f800000, 0xbf800000, 0x3f800000), # exact cancellation
            (0x3f800001, 0x3f7ffffe, 0xbf800000), # fused residual lost by separate multiply
            (0x7f7fffff, 0x7f7fffff, 0xff7fffff), # overflow
            (0x7f000000, 0x40000000, 0xff000000), # finite fused result after overflowing product
            (0x00800000, 0x3e000000, 0x80000001), # subnormal output and scaled product
            (0x80800000, 0x3f000000, 0),
            (0x007fffff, 1, 0x80000001),          # subnormal to normal
            (1, 1, 0),                           # product below the smallest subnormal
            (0x80000001, 1, 0),
        ]
        randomizer = random.Random(940650)
        while len(rows) < 128:
            row = tuple(randomizer.getrandbits(32) for _ in range(3))
            if all(bits & 0x7f800000 != 0x7f800000 for bits in row):
                rows.append(row)
        stdin = b''.join(struct.pack('<3I', *row) for row in rows)
        for name, (op, _, scale, ftz) in VARIANTS.items():
            result = subprocess.run([exe, self.work / (name + '.spv')], input=stdin,
                                    capture_output=True, timeout=60, check=True)
            self.assertNotIn(b'Validation Error', result.stderr + result.stdout)
            values = list(struct.iter_unpack('<3I', result.stdout))
            self.assertEqual(len(values), len(rows))
            for row, got in zip(rows, values, strict=True):
                with self.subTest(shader=name, inputs=tuple(map(hex, row))):
                    self.assertEqual(got, tuple(model(op, row, mode, scale, ftz) for mode in (1, 2, 3)))
        a, b = 0x11223344, 0x55667788
        result = subprocess.run([exe, self.work / 'ldc.spv'], input=struct.pack('<3I', a, b, 0),
                                capture_output=True, timeout=60, check=True)
        self.assertNotIn(b'Validation Error', result.stderr + result.stdout)
        self.assertEqual(result.stdout, struct.pack('<3I', a, b, 0))


if __name__ == '__main__':
    unittest.main()
