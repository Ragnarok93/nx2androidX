"""Review the exact-build BOTW clock plan without requiring game files."""
from pathlib import Path
import runpy
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'))
profile = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'nxnative/dm/games/01007EF00011E000/patches.py'))
prepare, apply = profile['prepare'], profile['apply']

V190 = 'cd57b23fa4bbad65803d9788c01821ee'
V160 = '8e9978d50bdd20b4c8395a106c27ffde'
STATE = 0x3000000
CODE = STATE + 0x4000


def target(pc, word):
    imm = word & 0x3ffffff
    return pc + 4 * (imm - (1 << 26) if imm & (1 << 25) else imm)


def page(pc, word):
    imm = ((word >> 5) & 0x7ffff) << 2 | ((word >> 29) & 3)
    return (pc & ~0xfff) + 4096 * (imm - (1 << 21) if imm & (1 << 20) else imm)


class Context:
    def __init__(self, rows):
        self.state = STATE
        self.next = CODE
        self.original = {off: old for off, old, _ in rows}
        self.writes = {}
        self.emitted = []

    def here(self):
        return self.next

    def site(self, off, old):
        if self.original.get(off) != old:
            raise ValueError('expected-byte mismatch')

    def emit(self, word):
        self.emitted.append(word)
        self.next += 4

    def put(self, off, words, reason):
        self.writes[off] = words[0]


class BotwFractionalPlan(unittest.TestCase):
    def test_190_reverts_legacy_and_uses_separate_data_page(self):
        rows, helper = prepare(V190, CODE, STATE, True)
        self.assertEqual(len(rows), 18)
        words = {off: (old, word) for off, old, word in rows}
        self.assertEqual(words[0x112670c], ('4041201e', 0x1e204160))
        self.assertEqual(words[0x112691c], ('03000014', 0xb40000c0))
        self.assertEqual(words[0x151d448][1], 0x14000003)
        self.assertEqual(page(0x151d46c, words[0x151d46c][1]), STATE+0x1000)
        self.assertEqual(page(0x12670a4, words[0x12670a4][1]), STATE+0x1000)
        self.assertEqual(words[0x12670ac][1], 0xbd400901)
        self.assertEqual(words[0x151d470][1], 0xbd400121)
        self.assertEqual(words[0x1280ee4][1], 0xbd4000e0)
        self.assertEqual(helper[1], 0x390040e1)
        self.assertEqual(page(CODE, helper[0]), STATE+0x1000)
        self.assertEqual(target(CODE+8, helper[2]), 0xd0b208)
        for off in (0xd13910, 0xd140d0):
            self.assertEqual(words[off][1] >> 26, 37)
            self.assertEqual(target(off, words[off][1]), CODE)
        self.assertNotIn(0x1266880, words)
        self.assertNotIn(0x126686c, words)
        self.assertNotIn(0xeb0f88, words)

    def test_160_distinct_offsets_and_ragdoll_step(self):
        rows, helper = prepare(V160, CODE, STATE, False)
        self.assertEqual(len(rows), 13)
        words = {off: (old, word) for off, old, word in rows}
        self.assertEqual(words[0x1618480], ('090140bd', 0x1e2e1009))
        self.assertEqual(words[0xe557e8][1], 0x52800069)
        self.assertEqual(page(0x150ab50, words[0x150ab50][1]), STATE+0x1000)
        self.assertEqual(words[0x1821588][1], 0xbd400140)
        self.assertEqual(helper[1], 0x390040e0)
        self.assertEqual(target(CODE+8, helper[2]), 0x21282a0)
        for off in (0xfaf62c, 0xfafe5c):
            self.assertEqual(target(off, words[off][1]), CODE)
        self.assertNotIn(0x112670c, words)

    def test_all_guards_before_any_write(self):
        for build, legacy in ((V190, True), (V160, False)):
            rows, helper = prepare(build, CODE, STATE, legacy)
            for off, _, _ in rows:
                with self.subTest(build=build, off=off):
                    ctx = Context(rows)
                    ctx.original[off] = 'bad'
                    with self.assertRaises(ValueError):
                        apply(ctx, build, legacy)
                    self.assertEqual(ctx.writes, {})
                    self.assertEqual(ctx.emitted, [])
            ctx = Context(rows)
            apply(ctx, build, legacy)
            self.assertEqual(ctx.writes, {off: word for off, _, word in rows})
            self.assertEqual(ctx.emitted, list(helper))

    def test_invalid_identity_layout_or_wrong_legacy_mode(self):
        for args in [('bad', CODE, STATE, True), (V190, CODE, STATE, False),
                     (V160, CODE, STATE, True), (V190, CODE+1, STATE, True),
                     (V190, CODE, STATE+1, True), (V190, STATE+0x1000, STATE, True),
                     (V190, 0x90000000, STATE, True)]:
            with self.subTest(args=args), self.assertRaises((ValueError, AssertionError)):
                prepare(*args)
