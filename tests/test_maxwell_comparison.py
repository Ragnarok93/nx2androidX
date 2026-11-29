"""Compare live and constant-folded Maxwell FSET through the Vulkan translator."""
import json
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

from test_maxwell_prmt import EXIT, PROJECT, ROOT, code
from test_maxwell_rounding import ldc, stg


def mov32i(reg, bits):
    return (0x0100 << 48) | (bits << 20) | (7 << 16) | (15 << 12) | reg


def fset(cond, a, b, ftz=False, invert=False):
    # FSET.BF: true is the bits of 1.0f, false is 0. PT AND is identity;
    # PT XOR is the complement, without relying on a host-side inversion.
    return ((0x58 << 56) | (int(ftz) << 55) | (1 << 52) | (cond << 48)
            | (2 * int(invert) << 45) | (7 << 39) | (b << 20)
            | (7 << 16) | (a << 8) | 4)


QNAN = 0x7fc00001
ONE = 0x3f800000
ROWS = [
    (QNAN, 0), (0, QNAN), (QNAN, QNAN),
    (0xffc00001, ONE), (ONE, 0x7f800001),
    (0, 0x80000000), (0x80000000, 0),
    (ONE, ONE), (ONE, 0xbf800000), (0xbf800000, ONE),
    (0x7f800000, 0x7f800000), (0xff800000, 0x7f800000),
    (0x7f800000, ONE), (1, 0), (0x80000001, 0),
    (0x007fffff, 0x00800000), (0x80000001, 0x80000000),
]


def comparison_model(cond, a, b, ftz):
    def value(bits):
        if ftz and (bits & 0x7fffffff) < 0x00800000:
            bits &= 0x80000000
        return struct.unpack('<f', struct.pack('<I', bits))[0]

    x, y = value(a), value(b)
    unordered = math.isnan(x) or math.isnan(y)
    # Maxwell FComp enumerates false, ordered relations, NUM, NAN,
    # unordered relations, true. Ordered NE explicitly excludes NaN.
    relations = (False, x < y, x == y, x <= y, x > y, x != y, x >= y, True)
    if cond == 15:
        return True
    if unordered:
        return cond >= 8
    return relations[cond & 7]


def comparison_shader(cond, ftz):
    return code(
        ldc(8, 0x310, wide=True), ldc(1, 0x400), ldc(2, 0x404),
        mov32i(3, QNAN),
        fset(cond, 1, 2, ftz), stg(4, 0),
        fset(cond, 3, 255, ftz), stg(4, 4),
        fset(cond, 1, 2, ftz, invert=True), stg(4, 8),
        EXIT)


class ComparisonOracle(unittest.TestCase):
    def test_nan_truth_table(self):
        for a, b in ((QNAN, 0), (0, QNAN), (QNAN, QNAN)):
            for ftz in (False, True):
                self.assertEqual(
                    [comparison_model(c, a, b, ftz) for c in range(16)],
                    [False] * 8 + [True] * 8)

    def test_finite_and_ftz_truth_table(self):
        self.assertEqual(
            [comparison_model(c, ONE, ONE, False) for c in range(16)],
            [False, False, True, True, False, False, True, True,
             False, False, True, True, False, False, True, True])
        self.assertTrue(comparison_model(2, 1, 0, True))
        self.assertFalse(comparison_model(2, 1, 0, False))


@unittest.skipUnless(shutil.which('dotnet') and os.environ.get('NX2A_TEST_VULKAN'),
                     'requires .NET SDK and NX2A_TEST_VULKAN')
class MaxwellComparison(unittest.TestCase):
    def test_live_and_folded_fset(self):
        with tempfile.TemporaryDirectory(prefix='nx_maxwell_compare_') as temp:
            work = Path(temp)
            build = work / 'tool'
            subprocess.run(['dotnet', 'build', str(PROJECT), '-c', 'Release',
                            '-o', str(build)], cwd=ROOT, check=True, timeout=300)
            jobs = []
            for ftz in (False, True):
                for cond in range(16):
                    key = f'cmp_{cond}_{int(ftz)}'
                    path = work / (key + '.bin')
                    path.write_bytes(comparison_shader(cond, ftz))
                    jobs.append(dict(key=key, stage='cs', code=str(path),
                                     tex={}, img={}, attr={}, fout={}, local=[1, 1, 1]))
            manifest = work / 'jobs.json'
            manifest.write_text(json.dumps(jobs))
            subprocess.run(['dotnet', str(build / 'dmsh_xlate.dll'), str(manifest),
                            str(work)], check=True, timeout=90)
            exe = work / 'readback'
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra',
                            '-Werror', ROOT / 'tests/vk_maxwell_rounding.c',
                            '-lvulkan', '-o', exe], check=True)
            stdin = b''.join(struct.pack('<3I', a, b, 0) for a, b in ROWS)
            validator = shutil.which('spirv-val')
            self.assertIsNotNone(validator, 'GPU gate requires independent SPIR-V validation')
            for ftz in (False, True):
                for cond in range(16):
                    key = f'cmp_{cond}_{int(ftz)}'
                    with self.subTest(shader=key):
                        path = work / (key + '.spv')
                        resources = json.loads(path.with_suffix('.res.json').read_text())
                        self.assertEqual(resources['notes'], [])
                        subprocess.run([validator, '--target-env', 'vulkan1.3', path],
                                       check=True, timeout=30)
                        # The negated ordered comparisons require no OpIsNan.
                        # EQU is deliberately excluded: it still needs NaN checks.
                        if cond in (9, 11, 12, 13, 14):
                            raw = path.read_bytes()
                            words = struct.unpack(f'<{len(raw) // 4}I', raw)
                            cursor, opcodes = 5, []
                            while cursor < len(words):
                                count, opcode = words[cursor] >> 16, words[cursor] & 0xffff
                                self.assertGreater(count, 0)
                                opcodes.append(opcode)
                                cursor += count
                            self.assertEqual(cursor, len(words))
                            self.assertNotIn(156, opcodes)  # OpIsNan
                        result = subprocess.run([exe, path], input=stdin, capture_output=True,
                                                check=True, timeout=60)
                        self.assertNotIn(b'Validation Error', result.stderr + result.stdout)
                        got = list(struct.iter_unpack('<3I', result.stdout))
                        self.assertEqual(len(got), len(ROWS))
                        folded = comparison_model(cond, QNAN, 0, ftz)
                        for (a, b), actual in zip(ROWS, got, strict=True):
                            live = comparison_model(cond, a, b, ftz)
                            expected = tuple(ONE if v else 0 for v in (live, folded, not live))
                            with self.subTest(a=hex(a), b=hex(b)):
                                self.assertEqual(actual, expected)


if __name__ == '__main__':
    unittest.main()
