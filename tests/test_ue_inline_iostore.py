"""Synthetic inline UE/IoStore regression fixtures; no game files or production keys.

Adapted from seedds/nxnative f5f6d4b (MIT).
"""
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'nxnative/dm/gfx/tools'))
import uepak
_had = os.environ.get('DM_GAME')
os.environ['DM_GAME'] = '0100606026F12000'
import shader_split as ss
if _had is None: os.environ.pop('DM_GAME', None)
else: os.environ['DM_GAME'] = _had

def chunk_id(n, kind):
    return struct.pack('<QHBB', n, 0, 0, kind)


LIB = chunk_id(1, uepak.IO_SHADER_LIBRARY)
GROUP = chunk_id(2, uepak.IO_SHADER_CODE)
OTHER = chunk_id(3, uepak.IO_SHADER_CODE)


def library(groups):
    """One shader per group: (chunk ID, decoded bytes, stored bytes), frequency pixel."""
    n = len(groups)
    b = struct.pack('<II', 1, 1) + bytes(20) + struct.pack('<I', n) + bytes(20 * n)
    b += struct.pack('<I', n) + b''.join(gid for gid, _, _ in groups)
    b += struct.pack('<III', 1, 0, n) + struct.pack('<I', n)
    b += b''.join(struct.pack('<Q', 3 | i << 4) for i in range(n))
    b += struct.pack('<I', n)
    b += b''.join(struct.pack('<IIII', i, 1, len(raw), len(stored)) for i, (_, raw, stored) in enumerate(groups))
    return b + struct.pack(f'<I{n}I', n, *range(n))


def container(root, name, chunks, encrypted=False, compressed=False, version=8, directory=b''):
    """A minimal TOC with each chunk in a separate 4 KB block. Oodle's test stand-in is zlib."""
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    head = bytearray(144); head[:16] = uepak.TOC_MAGIC; head[16] = version
    struct.pack_into('<9I', head, 20, 144, len(chunks), len(chunks), 12, int(compressed), 32, 4096, len(directory), 1)
    head[80] = (2 if encrypted else 0) | (8 if directory else 0)
    ids, ranges, blocks, data = bytearray(), bytearray(), bytearray(), bytearray()
    for i, (gid, raw) in enumerate(chunks):
        stored = zlib.compress(raw) if compressed else raw
        ids += gid; ranges += (i * 4096).to_bytes(5, 'big') + len(raw).to_bytes(5, 'big')
        blocks += len(data).to_bytes(5, 'little') + len(stored).to_bytes(3, 'little') + len(raw).to_bytes(3, 'little') + bytes([int(compressed)])
        data += stored
    path.write_bytes(head + ids + ranges + blocks + (b'Oodle' + bytes(27) if compressed else b'') + directory)
    path.with_suffix('.ucas').write_bytes(data)
    return path


def fstr(s):
    return struct.pack('<i', len(s) + 1) + s.encode() + b'\0'


def directory(paths, mount='../../../'):
    """FIoDirectoryIndexResource for {chunk index: 'Dir/File'}: the root, one directory per first path part, their files"""
    none = 0xffffffff
    tops = sorted({v.split('/')[0] for v in paths.values()}); strs = tops + sorted(v.split('/')[1] for v in paths.values())
    dirs = [(none, 1 if tops else none, none, none)]; files = []
    for k, top in enumerate(tops):
        first = none
        for chunk, v in sorted(paths.items()):
            if v.split('/')[0] == top: files.append((strs.index(v.split('/')[1]), first, chunk)); first = len(files) - 1
        dirs.append((strs.index(top), none, k + 2 if k + 1 < len(tops) else none, first))
    b = fstr(mount) + struct.pack('<i', len(dirs)) + b''.join(struct.pack('<4I', *d) for d in dirs)
    b += struct.pack('<i', len(files)) + b''.join(struct.pack('<3I', *f) for f in files)
    return b + struct.pack('<i', len(strs)) + b''.join(fstr(x) for x in strs)


def pak11(path, names):
    """A version 11 pak's footer and encoded index, as far as uepak.inline_shaders reads them: only the directory index's names"""
    d = b''.join(n.encode() + b'\0' for n in names)
    index = fstr('../../../') + struct.pack('<iQ', len(names), 0) + struct.pack('<i', 0) + struct.pack('<iQQ', 1, 0, len(d)) + bytes(20)
    path.write_bytes(d + index + bytes(16) + b'\0' + struct.pack('<IIQQ', uepak.PAK_MAGIC, 11, len(d), len(index)) + bytes(20) + bytes(32 * 5))


def aes_encrypt(key, data):
    try: from Crypto.Cipher import AES
    except ImportError: from Cryptodome.Cipher import AES
    return AES.new(key, AES.MODE_ECB).encrypt(data)


def pad16(b):
    return b + bytes(-len(b) % 16)


def pak11_encrypted(path, names, key, mount='../../../'):
    """pak11 with its index and directory index encrypted (DRAGON BALL Sparking! ZERO); no names: the empty pak beside a container, mount point "/\""""
    d = pad16(b''.join(n.encode() + b'\0' for n in names))
    index = pad16(fstr(mount) + struct.pack('<iQ', len(names), 0) + struct.pack('<i', 0) + struct.pack('<iQQ', 1, 0, len(d)) + bytes(20))
    path.write_bytes(aes_encrypt(key, d) + aes_encrypt(key, index) + bytes(16) + b'\1' + struct.pack('<IIQQ', uepak.PAK_MAGIC, 11, len(d), len(index)) + bytes(20) + bytes(32 * 5))


class InlineIoStore(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.romfs = self.root / 'RomFS'
        self.romfs.mkdir()

    KEY = bytes(range(40, 72))

    def sparking_zero(self):
        """DRAGON BALL Sparking! ZERO's layout: pakchunk0's encrypted index names the global shader cache, its encrypted container holds the export bundles (data and directory index encrypted),
        and pakchunk1's pak is empty (mount point "/") beside a container of its own"""
        k = self.KEY
        p0, p1 = self.romfs / 'pakchunk0-Switch.pak', self.romfs / 'pakchunk1-Switch.pak'
        pak11_encrypted(p0, ['Engine/GlobalShaderCache-SP_GLSL_SWITCH.bin'], k); pak11_encrypted(p1, [], k, mount='/')
        raw = b'scanned bundle..' * 2
        toc = container(self.romfs, 'pakchunk0-Switch.utoc', [(chunk_id(1, uepak.IO_EXPORT_BUNDLE), raw), (chunk_id(2, 6), b'header' + bytes(10))], encrypted=True, version=5,
                        directory=aes_encrypt(k, pad16(directory({0: 'Game/M_A.uasset'}))))
        ucas = toc.with_suffix('.ucas'); ucas.write_bytes(aes_encrypt(k, ucas.read_bytes()))   # each block a multiple of 16 bytes, so ECB over the file is ECB per block
        container(self.romfs, 'pakchunk1-Switch.utoc', [(chunk_id(3, uepak.IO_EXPORT_BUNDLE), bytes(16))], encrypted=True, version=5)
        img = bytes(0x1000) + os.urandom(64) + k + os.urandom(64)   # main: the key in its read-only data, after a text of 0x1000 bytes
        return str(p0), str(p1), toc, raw, (img, 0x1000, len(img))

    def test_an_encrypted_index_is_read_with_mains_key(self):
        p0, p1, _, _, img = self.sparking_zero()
        self.assertTrue(uepak.inline_shaders(p0, self.KEY))
        self.assertFalse(uepak.inline_shaders(p0))   # no key: counted as one with shader code archives (Octopath Traveler 0), as before
        self.assertIsNone(uepak.inline_shaders(p1, self.KEY))   # names no file: neither kind
        with patch.object(uepak, 'nso_image', return_value=img):
            self.assertEqual(uepak.unreal_paks(str(self.romfs), inline=True, mains=['main']), [p0])
            self.assertEqual(uepak.unreal_paks(str(self.romfs), inline=False, mains=['main']), [])   # no decode step
            self.assertEqual(len(uepak.unreal_paks(str(self.romfs), mains=['main'])), 2)

    def test_split_reads_an_encrypted_container_with_the_key_of_the_pak_beside_it(self):
        p0, _, toc, raw, img = self.sparking_zero()
        with patch.object(uepak, 'nso_image', return_value=img), patch.object(uepak, 'Pak') as pk:
            pk.return_value.mount, pk.return_value.files = '../../../', {}
            files = [(str(f), f.name) for f in sorted(self.romfs.iterdir())]
            jobs, taken = ss.ue_legacy_jobs(files, mains=['main'])
        io = [(Path(p).name, a) for p, _, a in jobs if a[0] == ss.UE_IO]
        # every container in the inline pak's folder is scanned, pakchunk1's too (its empty pak names nothing; the engine mounts all of them), each with the key
        self.assertEqual(io, [('pakchunk0-Switch.utoc', (ss.UE_IO, (0,), self.KEY)), ('pakchunk1-Switch.utoc', (ss.UE_IO, (0,), self.KEY))])
        self.assertIn(str(toc), taken)
        self.assertEqual(uepak.Toc(str(toc)).names(), {})   # without the key the directory index is not read
        seen = []
        ss._PAKS.pop(str(toc), None); self.addCleanup(ss._PAKS.pop, str(toc), None)
        with patch.object(ss, 'ue_inline_shaders', side_effect=lambda d, label, out: seen.append((d, label))):
            ss.ue_io_shaders(str(toc), 'pakchunk0-Switch.utoc', (0,), [], self.KEY)
        self.assertEqual(seen, [(raw, '/pakchunk0-Switch.utoc#Game/M_A.uasset')])

    def test_shared_library_is_not_inline(self):
        pak = self.romfs / 'Game.pak'
        pak11(pak, ['Engine/GlobalShaderCache-X.bin'])
        container(self.romfs, 'Game.utoc', [(chunk_id(1, uepak.IO_EXPORT_BUNDLE), b'export'), (LIB, b'library')])
        self.assertFalse(uepak.inline_shaders(str(pak)))
        self.assertEqual(uepak.io_shader_tocs(str(self.romfs)), [str(self.romfs / 'Game.utoc')])

    def test_tagged_inline_job_is_not_skipped_as_modern_pack(self):
        path = container(self.romfs, 'Game.utoc', [(chunk_id(1, uepak.IO_EXPORT_BUNDLE), b'export')])
        with patch.object(ss, 'ue_io_shaders') as reader:
            ss.scan_file((str(path), path.name, (ss.UE_IO, (0,))))
        reader.assert_called_once_with(str(path), path.name, (0,), [], None)

    def test_oodle_table_requires_proof(self):
        code = b'\x8c\x06' + bytes(10)
        table = struct.pack('<I', 1) + bytes(20) + struct.pack('<II', 1, len(code)) + code + struct.pack('<IB', 100, 3)
        self.assertEqual(uepak.shader_map_entries(table, lambda row: False), [])
        self.assertEqual(uepak.shader_map_entries(table, lambda row: True), [(32, len(code), 100, 3)])

if __name__ == '__main__':
    unittest.main()
