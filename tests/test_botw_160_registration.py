"""The 1.6.0 Android rewrite is opt-in by exact build and independent of 1.9.0."""
import os
import runpy
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'
sys.path.insert(0, str(DM / 'tools'))
FOLDER = DM / 'games/01007EF00011E000'
V160 = '8e9978d50bdd20b4c8395a106c27ffde'
V190 = 'cd57b23fa4bbad65803d9788c01821ee'
STATE = 0x3000000
CODE = STATE + 0x4000
MARK = 'BOTW verified fractional clock plan'


class Context:
    def __init__(self, rows):
        self.state = STATE
        self.next = CODE
        self.original = {off: old for off, old, _ in rows}
        self.writes = {}
        self.emitted = []
        self.render_scale = 0

    def here(self): return self.next

    def site(self, off, old):
        if self.original.get(off) != old:
            raise ValueError('expected-byte mismatch')

    def emit(self, word):
        self.emitted.append(word)
        self.next += 4

    def put(self, off, words, reason):
        self.writes[off] = (words[0], reason)


class Botw160Registration(unittest.TestCase):
    def test_exact_registered_module_identities_and_independent_shader_input(self):
        rows = [line.split('\t') for line in (FOLDER/'game.tsv').read_text().splitlines()
                if line and not line.startswith('#')]
        self.assertIn(['build','v786432','1.6.0','main='+V160,
                       'subsdk0=93ff8252d975adf07230cb86c83301c5',
                       'sdk=fcf93a41b08c5193a1410d262602dc62'], rows)
        self.assertIn(['version_shaders','v786432','v786432'], rows)
        self.assertIn(['package','v1114112'], rows)
        self.assertIn(['shader_versions','v1114112'], rows)
        self.assertEqual([r[1] for r in rows if r[0]=='build'][-1], 'v1114112')

    def test_android_160_has_only_its_own_guarded_fractional_plan(self):
        with patch.dict(os.environ, {'DM_TARGET':'android'}):
            profile = runpy.run_path(str(FOLDER/'patches.py'))
            rows, helper = profile['prepare'](V160,CODE,STATE,False)
            ctx = Context(rows)
            profile['FRAME_STEP'][V160](ctx)
            self.assertEqual(ctx.writes,{off:(word,MARK) for off,_,word in rows})
            self.assertEqual(ctx.emitted,list(helper))
            self.assertEqual(ctx.render_scale,0)  # 1.9.0 addresses must not be reused
            self.assertIn(V190,profile['FRAME_STEP'])
            for off,_,_ in rows:
                bad=Context(rows); bad.original[off]='bad'
                with self.assertRaises(ValueError): profile['FRAME_STEP'][V160](bad)
                self.assertEqual(bad.writes,{})
                self.assertEqual(bad.emitted,[])
        with patch.dict(os.environ, {'DM_TARGET':'apple'}):
            profile=runpy.run_path(str(FOLDER/'patches.py'))
            self.assertNotIn(V160,profile['FRAME_STEP'])
            self.assertIn(V190,profile['FRAME_STEP'])
