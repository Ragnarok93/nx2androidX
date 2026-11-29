"""Synthetic igArchive v13 members, including mixed stored/LZMA blocks."""
import lzma
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'nxnative/dm/gfx/tools'))
import igarchive

MAGIC = b'\x91\x68\x86\x19'
BLOCK = 0x8000
SECTOR = 0x800
FILTER = dict(id=lzma.FILTER_LZMA1, dict_size=4096, lc=3, lp=0, pb=2)


def fixture(*, bad=None):
    # One stored member and one compressed member, with magic across a block boundary.
    raw = b'x' * (BLOCK - 2) + MAGIC + b'y' * 111
    compressed = lzma.compress(raw[:BLOCK], format=lzma.FORMAT_RAW, filters=[FILTER])
    packed = struct.pack('<IBI', len(compressed), 93, 4096) + compressed
    assert len(packed) < SECTOR
    names = bytearray(8)
    for i, name in enumerate((b'plain.bin', b'shader.igz')):
        struct.pack_into('<I', names, i * 4, len(names))
        names += b'build\0' + name + b'\0'
    buf = bytearray(4 * SECTOR)
    struct.pack_into('<4s9IQII', buf, 0, b'IGA\x1a', 13, 0, 2, SECTOR, 0, 0, 0, 0, 2, 0x100, len(names), 0)
    struct.pack_into('<4I', buf, 0x40, SECTOR, 0, 12, 0xffffffff)
    struct.pack_into('<4I', buf, 0x50, SECTOR * 2, 1, len(raw), 0x20000000)
    buf[0x60:0x62] = bytes([0x80, 1])
    buf[0x100:0x100+len(names)] = names
    buf[SECTOR:SECTOR+12] = b'not a shader'
    buf[2*SECTOR:2*SECTOR+len(packed)] = packed
    buf[3*SECTOR:3*SECTOR+len(raw[BLOCK:])] = raw[BLOCK:]
    if bad == 'dictionary': struct.pack_into('<I', buf, 2*SECTOR+5, 0x80000000)
    if bad == 'block index': struct.pack_into('<I', buf, 0x5c, 0x20000002)
    if bad == 'name': struct.pack_into('<I', buf, 0x104, 0xffffffff)
    if bad == 'range': struct.pack_into('<I', buf, 0x50, 0xffffff00)
    if bad == 'compressed length': struct.pack_into('<I', buf, 2*SECTOR, 0xffffffff)
    if bad == 'version': struct.pack_into('<I', buf, 4, 14)
    if bad == 'truncated': del buf[3*SECTOR+3:]
    return bytes(buf), raw


class IgArchive(unittest.TestCase):
    def test_shader_member_exact_across_blocks(self):
        data, raw = fixture()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'test.pak'
            path.write_bytes(data)
            actual = [(name, bytes(blob)) for name, blob in igarchive.shader_members(path, scratch=tmp)]
            self.assertEqual(actual, [('shader.igz', raw)])
            self.assertEqual(list(Path(tmp).iterdir()), [path])

    def test_corrupt_archives_rejected(self):
        for bad in ('dictionary', 'block index', 'name', 'range', 'compressed length', 'version', 'truncated'):
            with self.subTest(bad=bad), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / 'bad.pak'
                path.write_bytes(fixture(bad=bad)[0])
                with self.assertRaises(ValueError):
                    list(igarchive.shader_members(path, scratch=tmp))
                self.assertEqual(list(Path(tmp).iterdir()), [path])


if __name__ == '__main__':
    unittest.main()
