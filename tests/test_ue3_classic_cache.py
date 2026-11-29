"""Classic UE3 cache decode/reader contracts, using synthetic records."""
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

os.environ.setdefault('DM_GAME', '010015100B514000')
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'))
import shader_split as split

def record(seed, extra=False):
    code = bytearray(0x100)
    code[:4] = split.GFX_MAGIC
    struct.pack_into('<I', code, 0x30, 5 << 10)
    code[0x80] = seed
    ctl = bytearray(0x880)
    ctl[:4] = split.CTL_MAGIC
    struct.pack_into('<I', ctl, 0x20, len(ctl))
    struct.pack_into('<I', ctl, 0x704, len(code))
    return struct.pack('<III', len(code)+len(ctl)+16, len(code), len(ctl)) + bytes(4 if extra else 0) + code + ctl

def package(body, compress, wide):
    summary = split.UE3_TAG + struct.pack('<HH', 864, 0x80e3) + b'summary.'
    block = 256
    blocks = [body[i:i+block] for i in range(0, len(body), block)]
    stored = [compress(b) for b in blocks]
    word = '<QQ' if wide else '<II'
    chunk = split.UE3_TAG + bytes(4 if wide else 0) + struct.pack('<QQQ' if wide else '<III', block, sum(map(len, stored)), len(body))
    return summary + chunk + b''.join(struct.pack(word, len(c), len(b)) for c,b in zip(stored, blocks)) + b''.join(stored), summary

class ClassicCache(unittest.TestCase):
    def test_stored_zlib_and_external_decoder(self):
        body = record(1) + record(2, True)
        for wide in (False, True):
            for compress in (lambda b:b, zlib.compress, lambda b:b'xx'+b):
                d, summary = package(body, compress, wide)
                out = io.BytesIO()
                with patch.object(split, 'oodle', side_effect=lambda c,n:c[2:]):
                    split.ue3_decode(d, 'cache.xxx', out)
                self.assertEqual(out.getvalue(), summary+body)
                self.assertEqual([x[1] for x in split.ue3_shaders(out.getvalue(), 'cache.xxx')], ['ps','ps'])

    def test_bad_table_or_trailing_data_fails(self):
        d, summary = package(record(1), zlib.compress, False)
        for bad in (d[:-1], d+b'bad'):
            with self.assertRaises(SystemExit):
                split.ue3_decode(bad, 'cache.xxx', io.BytesIO())

    def test_file_route_uses_classic_cache_reader(self):
        with tempfile.TemporaryDirectory() as d, patch.object(split, 'SPILL_DIR', ''):
            p = Path(d) / 'CombinedShaderCache-Switch.xxx'
            p.write_bytes(package(record(1), zlib.compress, False)[0])
            rel, keys, pairs, trees = split.scan_file((str(p), p.name))
            self.assertEqual(rel, p.name)
            self.assertEqual(len(keys), 1)
            self.assertEqual(next(iter(keys.values()))[1], 'ps')
            self.assertEqual(pairs, set())
