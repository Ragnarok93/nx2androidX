"""Profile-scoped shader-key masking; no game content needed."""
import hashlib
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'nxnative/dm/games'), str(ROOT / 'nxnative/dm/gfx/tools')]
import game
from shader_stage import key_control

class ShaderKeyMask(unittest.TestCase):
    def test_profile_range(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'game.tsv'
            for text, expected in [('0x770+0x78', (0x770, 0x78)), ('0+0', (0, 0))]:
                p.write_text('shader_key_skip\t' + text + '\n')
                self.assertEqual(game.Game(p.parent).shader_key_skip(), expected)
            for text in ('0x704+4', '0x10+4', '0x870+0x20', '-1+4', '0x770+-1', 'bad'):
                p.write_text('shader_key_skip\t' + text + '\n')
                with self.assertRaises(ValueError):
                    game.Game(p.parent).shader_key_skip()

    def test_mask_only_metadata_and_preserve_original(self):
        a = bytearray(0x880)
        struct.pack_into('<I', a, 0x20, 0x880)
        b = bytearray(a)
        b[0x778] = 123
        self.assertNotEqual(key_control(a), key_control(b))
        self.assertEqual(key_control(a, (0x770, 0x78)), key_control(b, (0x770, 0x78)))
        self.assertEqual(b[0x778], 123)
        b[0x704] = 1
        self.assertNotEqual(key_control(a, (0x770, 0x78)), key_control(b, (0x770, 0x78)))
        struct.pack_into('<I', b, 0x20, 0x760)
        self.assertEqual(key_control(b, (0x770, 0x78)), bytes(b[:0x760]))
