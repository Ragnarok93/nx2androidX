"""Check BOTW 1.9.0 menu repeat's byte-guarded VFR stub and branch targets."""
import runpy
import sys
import unittest
from pathlib import Path

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'
BUILD = 'cd57b23fa4bbad65803d9788c01821ee'


def branch_target(pc, word, bits=26, shift=0):
    imm = (word >> shift) & ((1 << bits) - 1)
    if imm & (1 << (bits - 1)):
        imm -= 1 << bits
    return pc + 4 * imm


def adrp_target(pc, word):
    imm = ((word >> 5) & 0x7ffff) << 2 | ((word >> 29) & 3)
    if imm & (1 << 20):
        imm -= 1 << 21
    return (pc & ~0xfff) + imm * 4096


class Context:
    def __init__(self):
        self.state = 0x3000000
        self.next = self.state + 0x4000
        self.words = {}
        self.checked = {}
        self.cuts = {}
        self.render_scale = 0

    def here(self):
        return self.next

    def emit(self, word):
        self.words[self.next] = word
        self.next += 4

    def site(self, offset, expected):
        self.checked[offset] = expected

    def put(self, offset, words, reason):
        assert offset in self.checked
        self.cuts[offset] = words


class BotwMenuRepeat(unittest.TestCase):
    def test_repeat_uses_positive_vfr_ratio_and_preserves_original_fallback(self):
        sys.path.insert(0, str(DM / 'tools'))
        try:
            step = runpy.run_path(str(DM / 'games/01007EF00011E000/patches.py'))['FRAME_STEP'][BUILD]
        finally:
            sys.path.pop(0)
        ctx = Context()
        step(ctx)
        self.assertEqual(ctx.checked[0xeb0f80], '08f144f9')
        self.assertEqual(ctx.checked[0xeb0f88], '080140bd')
        self.assertNotIn(0xeb0f80, ctx.cuts)
        entry, = ctx.cuts[0xeb0f88]
        self.assertEqual(entry >> 26, 5)
        start = branch_target(0xeb0f88, entry)
        words = [ctx.words[start + 4*i] for i in range(9)]
        self.assertEqual(words[0], 0xbd400108)  # original 1.0
        self.assertEqual(adrp_target(start+4, words[1]), 0x1e93000)
        self.assertEqual(words[2], 0xf9444908)  # VFR global pointer
        self.assertEqual(words[3], 0xb40000a8)  # null -> original
        self.assertEqual(branch_target(start+12, words[3], 19, 5), start+32)
        self.assertEqual(words[4:8], [0xbd403d00, 0x1e202008, 0x5400004d, 0x1e204008])
        self.assertEqual(branch_target(start+24, words[6], 19, 5), start+32)
        self.assertEqual(branch_target(start+32, words[8]), 0xeb0f8c)
