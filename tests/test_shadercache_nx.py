"""Synthetic BioShock NVN caches: actual cross-block records and strict zlib framing."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'))
import shadercache_nx


def record(tag, extra=0):
    code = bytearray(128)
    code[:4] = bytes.fromhex('78563412')
    struct.pack_into('<I', code, 0x30, tag << 10)
    ctl = bytearray(0x880 + extra)
    ctl[:4] = bytes.fromhex('34127698')
    struct.pack_into('<I', ctl, 0x20, 0x880)
    struct.pack_into('<I', ctl, 0x704, len(code))
    return struct.pack('<4I', len(ctl), len(code), 0, 0) + code + ctl, bytes(ctl[:0x880]), bytes(code)


def cache(version, parts):
    result = bytearray(struct.pack('<II', version, len(parts)))
    for part in parts:
        stored = zlib.compress(part)
        result += struct.pack('<I', len(stored))
        if version == 28:
            result += struct.pack('<I', len(part))
        result += stored
    return bytes(result)


class ShaderCacheNX(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.path = self.root / 'shadercache.nx'

    def read(self, data):
        self.path.write_bytes(data)
        return list(shadercache_nx.records(self.path, scratch=self.root))

    def test_cross_block_records_keep_offsets_and_control_hash_bytes(self):
        first, c1, k1 = record(1, 0x90)
        second, c2, k2 = record(5)
        raw = b'prefix' + first + second
        parts = [raw[i:i+97] for i in range(0, len(raw), 97)]
        for version in (13, 28):
            with self.subTest(version=version):
                self.assertEqual(self.read(cache(version, parts)),
                                 [(6+16+len(k1), c1, k1), (6+len(first)+16+len(k2), c2, k2)])
                self.assertEqual(list(self.root.iterdir()), [self.path])

    def test_bad_framing_and_decompression_are_rejected(self):
        raw, _, _ = record(1)
        good = cache(28, [raw])
        cases = [good[:-1], good+b'x', good[:12]+struct.pack('<I',len(raw)-1)+good[16:],
                 good[:16]+b'bad'+good[19:], cache(13, [b'x'*32769]), cache(13, [b'']),
                 cache(13, [b'not a shader']), struct.pack('<II', 99, 1)+good[8:]]
        for data in cases:
            with self.subTest(length=len(data)), self.assertRaises(ValueError):
                self.read(data)
        self.assertEqual(list(self.root.iterdir()), [self.path])

    def test_later_bad_block_exposes_no_partial_records(self):
        raw, _, _ = record(5)
        self.path.write_bytes(cache(13,[raw,b'x'])[:-1])
        with self.assertRaises(ValueError):
            next(shadercache_nx.records(self.path, scratch=self.root))

    def test_truncated_record_descriptors_are_rejected(self):
        raw, _, _ = record(1, 0x90)
        with self.assertRaisesRegex(ValueError, 'truncated record'):
            self.read(cache(13, [raw[:-1]]))


if __name__ == '__main__':
    unittest.main()
