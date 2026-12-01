"""Exercise registered BOTW Android/Apple rewrite routing and receipt markers."""
import os
import runpy
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'
sys.path.insert(0, str(DM / 'tools'))
from nso_asm import B

V190 = 'cd57b23fa4bbad65803d9788c01821ee'
V160 = '8e9978d50bdd20b4c8395a106c27ffde'
STATE = 0x3000000
CODE = STATE + 0x4000
MARK = 'BOTW verified fractional clock plan'


class Context:
    def __init__(self, original):
        self.state = STATE
        self.next = CODE
        self.original = original.copy()
        self.checked = set()
        self.writes = {}
        self.words = {}
        self.render_scale = 0

    def here(self):
        return self.next

    def site(self, off, old):
        if self.original.get(off) != old:
            raise ValueError(f'expected-byte mismatch at {off:#x}')
        self.checked.add(off)

    def emit(self, word):
        self.words[self.next] = word
        self.next += 4

    def put(self, off, words, reason):
        assert off in self.checked
        self.writes[off] = (words[0], reason)


class BotwFractionalRegistration(unittest.TestCase):
    def test_registered_android_and_apple_paths(self):
        with patch.dict(os.environ, {'DM_TARGET': 'apple'}):
            profile = runpy.run_path(str(DM / 'games/01007EF00011E000/patches.py'))
        step = profile['FRAME_STEP'][V190]
        self.assertNotIn(V160, profile['FRAME_STEP'])
        rows, helper = profile['prepare'](V190, CODE, STATE, True)
        originals = {off: old for off, old, _ in rows}
        originals.update({0x11269b8: 'fd7bbea9', 0x151d3d0: 'fd7bbea9',
                          0xeb0f80: '08f144f9', 0xeb0f88: '080140bd',
                          0x1266880: '88ae40f9',
                          0x126686c: B(0x126686c, 0x1266950).to_bytes(4, 'little').hex()})
        with patch.dict(os.environ, {'DM_TARGET': 'android'}):
            ctx = Context(originals)
            step(ctx)
            self.assertEqual({off: word for off, (word, reason) in ctx.writes.items() if reason == MARK},
                             {off: word for off, _, word in rows})
            self.assertEqual([ctx.words[CODE+4*i] for i in range(3)], list(helper))
            self.assertNotIn(0x11269b8, ctx.writes)
            self.assertNotIn(0x151d3d0, ctx.writes)
            self.assertEqual(ctx.render_scale, 1)
            self.assertTrue({0xeb0f88, 0x1266880, 0x126686c} <= ctx.writes.keys())
            for off, _, _ in rows:
                broken = Context(originals)
                broken.original[off] = 'bad'
                with self.assertRaises(ValueError):
                    step(broken)
                self.assertEqual(broken.words, {})
                self.assertEqual(broken.writes, {})
        with patch.dict(os.environ, {'DM_TARGET': 'apple'}):
            ctx = Context(originals)
            step(ctx)
            self.assertFalse(any(reason == MARK for _, reason in ctx.writes.values()))
            self.assertTrue({0x11269b8, 0x151d3d0, 0xeb0f88, 0x1266880, 0x126686c} <= ctx.writes.keys())
            self.assertEqual(ctx.render_scale, 1)
