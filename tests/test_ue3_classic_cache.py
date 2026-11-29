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


def compact_record(ins0, data=b'', ins1=b'', *, x0=0x11, f710=0, b14=0, b15=0, b16=1, f724=0, x1=0x22, f794=0x40, compile_info=b'', meta_len=None):
    """A compact UE3 shader record: {u32 region_len, u32 meta_len (< 0x880), u32 0, region (ins0 || data || ins1), meta}."""
    region = ins0 + data + ins1
    meta = bytearray(max(0x28, 0x28 + len(compile_info), meta_len or 0))
    struct.pack_into('<5I', meta, 0x00, 1, len(ins0), len(data), x0, f710)
    meta[0x14], meta[0x15], meta[0x16] = b14, b15, b16
    struct.pack_into('<4I', meta, 0x18, f724, len(ins1), x1, f794)
    if compile_info:
        meta[0x28:0x28 + len(compile_info)] = compile_info
    if meta_len is not None:
        meta = meta[:meta_len]
    return struct.pack('<III', len(region), len(meta), 0) + region + bytes(meta)


class Ue3CompactRecordTests(unittest.TestCase):
    """UE3 compact records without stored NVN control sections (single-module, inline two-module VertexA+VertexB, multi-block c1 constants, metadata fields, lookalikes, and the CTL_MAGIC gate)."""
    # Maxwell SPH word 0: version 3 (0x60) | VTG (1) | stage 0 (VertexA) or stage 1 (VertexB), or PS (2) | stage 5.
    vs_a = struct.pack('<I', 0x0061) + bytes(0x6c)   # 0x70 bytes (0x30 + 0x70 = 0xa0 <= 0x100)
    vs_b = struct.pack('<I', 0x0461) + bytes(0x6c)   # 0x70 bytes
    ps = struct.pack('<I', 0x1462) + bytes(0x6c)     # 0x70 bytes
    c1_small = b'\x5a' * 0x40
    c1_large = b'\x3c' * 0x140   # > 0x100 bytes: requires 256-byte rounding (0x200), not a fixed 0x100 block

    def test_two_module_vertex_record(self):
        rec = compact_record(self.vs_a, self.c1_small, self.vs_b, x0=0x11, f710=0x33, b14=1, b15=0, b16=1, f724=0x44, x1=0x22, f794=0x40)
        got = split.ue3_shaders(rec, 'gs.bin')
        self.assertEqual([(w, st) for w, st, _, _ in got], [('gs.bin#UE3@0', 'vs')])
        ctl, code = got[0][2], got[0][3]
        self.assertEqual(list(struct.unpack_from('<5I', ctl, 0x6f8)), [len(self.vs_a), len(self.c1_small), 0x100, 0x300, 0x30])
        self.assertEqual(list(struct.unpack_from('<6I', ctl, 0x748)), [0x30, len(self.vs_a), 0x11, 0x230, len(self.vs_b), 0x22])
        self.assertEqual([struct.unpack_from('<I', ctl, o)[0] for o in (0x70c, 0x710, 0x714, 0x718, 0x724, 0x734, 0x794)], [0x11, 0x33, 1, 0, 0x44, 1, 0x40])
        self.assertEqual(len(code), 0x300)
        self.assertEqual(code[:4], split.GFX_MAGIC)
        self.assertEqual(code[0x30:0x30 + len(self.vs_a)], self.vs_a)
        self.assertEqual(code[0x100:0x100 + len(self.c1_small)], self.c1_small)
        self.assertEqual(code[0x200:0x230], bytes(0x30))
        self.assertEqual(code[0x230:0x230 + len(self.vs_b)], self.vs_b)
        self.assertEqual(code[0x230 + len(self.vs_b):], bytes(0x300 - 0x230 - len(self.vs_b)))

    def test_single_module_large_constants_and_full_metadata(self):
        info = bytes(range(0x18))
        rec = compact_record(self.ps, self.c1_large, x0=0x18, f710=0x04, b14=2, b15=1, b16=3, f724=0x55, f794=0x180, compile_info=info, meta_len=0x40)
        got = split.ue3_shaders(rec, 'plants.xxx')
        self.assertEqual([(w, st) for w, st, _, _ in got], [('plants.xxx#UE3@0', 'ps')])
        ctl, code = got[0][2], got[0][3]
        self.assertEqual(list(struct.unpack_from('<4I', ctl, 0x6f8)), [len(self.ps), len(self.c1_large), 0x100, 0x300])
        self.assertEqual(ctl[0x748:0x760], bytes(0x18))
        self.assertEqual([struct.unpack_from('<I', ctl, o)[0] for o in (0x70c, 0x710, 0x714, 0x718, 0x724, 0x734, 0x794)], [0x18, 0x04, 2, 0x10000, 0x55, 3, 0x180])
        self.assertEqual(ctl[0x7d0:0x7e8], info)
        self.assertEqual(len(code), 0x300)
        self.assertEqual(code[0x100:0x100 + len(self.c1_large)], self.c1_large)
        self.assertEqual(code[0x100 + len(self.c1_large):], bytes(0x300 - 0x100 - len(self.c1_large)))

    def test_two_module_with_large_constants(self):
        rec = compact_record(self.vs_a, self.c1_large, self.vs_b, x0=0x10, x1=0x20)
        got = split.ue3_shaders(rec, 'bigc1.xxx')
        self.assertEqual(len(got), 1)
        ctl, code = got[0][2], got[0][3]
        self.assertEqual(list(struct.unpack_from('<4I', ctl, 0x6f8)), [len(self.vs_a), len(self.c1_large), 0x100, 0x400])
        self.assertEqual(list(struct.unpack_from('<6I', ctl, 0x748)), [0x30, len(self.vs_a), 0x10, 0x330, len(self.vs_b), 0x20])
        self.assertEqual(code[0x330:0x330 + len(self.vs_b)], self.vs_b)

    def test_short_metadata_zero_pads_tail_fields(self):
        rec = compact_record(self.ps, self.c1_small, meta_len=0x20)
        got = split.ue3_shaders(rec, 'short.bin')
        self.assertEqual(len(got), 1)
        ctl = got[0][2]
        self.assertEqual(struct.unpack_from('<I', ctl, 0x794)[0], 0)
        self.assertEqual(ctl[0x7d0:0x7e8], bytes(0x18))

    def test_rejects_lookalikes_and_misaligned_code_lengths(self):
        # Bad SPH stage (stage nibble 7 is not a Maxwell graphics stage)
        bad_sph = compact_record(struct.pack('<I', (7 << 10) | 0x61) + bytes(0x6c), self.c1_small)
        self.assertEqual(split.ue3_shaders(bad_sph, 'bad_sph.xxx'), [])
        # Misaligned csz (0xe0: a256(0xe0) = 0x100 != a256(0x30 + 0xe0) = 0x200)
        misaligned = compact_record(struct.pack('<I', 0x1462) + bytes(0xdc), self.c1_small)
        self.assertEqual(split.ue3_shaders(misaligned, 'misaligned.xxx'), [])
        # Bad second-module SPH (pixel shader in VertexB slot)
        bad_second = compact_record(self.vs_a, self.c1_small, self.ps)
        self.assertEqual(split.ue3_shaders(bad_second, 'bad_second.xxx'), [])
        # Tail lengths do not sum to region length
        bad_len = bytearray(compact_record(self.vs_a, self.c1_small, self.vs_b))
        struct.pack_into('<I', bad_len, 12 + len(self.vs_a) + len(self.c1_small) + len(self.vs_b) + 0x1c, len(self.vs_b) + 4)
        self.assertEqual(split.ue3_shaders(bytes(bad_len), 'bad_len.xxx'), [])

    def test_stored_control_section_gates_compact_scan(self):
        stored = record(1)
        code, ctl = bytes(stored[12:12+0x100]), bytes(stored[12+0x100:])
        mixed = stored + compact_record(self.vs_a, self.c1_small, self.vs_b)
        got = split.ue3_shaders(mixed, 'mixed.bin')
        self.assertEqual([(st, c, k) for _, st, c, k in got], [('ps', ctl, code)])


    def test_disk_backed_compact_cache(self):
        with tempfile.TemporaryDirectory() as d, patch.object(split, 'SPILL_DIR', ''):
            p = Path(d) / 'CombinedShaderCache-Switch.xxx'
            p.write_bytes(package(compact_record(self.ps, self.c1_small), zlib.compress, False)[0])
            rel, keys, pairs, _ = split.scan_file((str(p), p.name))
            self.assertEqual(rel, p.name)
            self.assertEqual(len(keys), 1)
            self.assertEqual(next(iter(keys.values()))[1], 'ps')
            self.assertEqual(pairs, set())


class SharedCache(unittest.TestCase):
    @staticmethod
    def sections(seed):
        stored = record(seed)
        ctl = bytearray(stored[12+0x100:])
        ctl[0x7d0] = seed
        return bytes(stored[12:12+0x100]), bytes(ctl)

    def sidecar(self):
        c1, k1 = self.sections(1)
        c2, k2 = self.sections(2)
        header = split.UE3_TAG + struct.pack('<HHI', 846, 108, 32)
        header += b'\x10\0\0\0UniShaderBuffer\0'
        arrays = (k2 + k1, c1 + c2, b'reflection')
        return header + bytes(0x30) + b''.join(struct.pack('<I', len(b)) + b for b in arrays)

    @staticmethod
    def ref(code_off, ctl_off):
        return struct.pack('<I4s6I', 0x20, b'UNIS', 1, 0x100, code_off, 0x880, ctl_off, 0) + bytes(4)

    def test_independent_offsets_and_duplicate_refs(self):
        buffers = split.ue3_shared_buffers(self.sidecar(), 'sidecar')
        got = split.ue3_shared_shaders(b'BMSG' + self.ref(0, 0x880) + self.ref(0x100, 0) + self.ref(0, 0x880), 'cache', *buffers)
        c1, k1 = self.sections(1)
        c2, k2 = self.sections(2)
        self.assertEqual([(st, k, c) for _, st, k, c in got], [('ps', k1, c1), ('ps', k2, c2)])
        with self.assertRaisesRegex(SystemExit, 'outside'):
            split.ue3_shared_shaders(self.ref(0x200, 0), 'cache', *buffers)
        with self.assertRaisesRegex(SystemExit, 'reflection array'):
            split.ue3_shared_buffers(self.sidecar()[:-1], 'sidecar')

    def test_sidecar_owns_siblings_once(self):
        with tempfile.TemporaryDirectory() as d, patch.object(split, 'SPILL_DIR', ''):
            folder = Path(d)
            sidecar = folder / 'UniShaderBuffer-NX64.upk'
            cache = folder / 'GlobalShaderCache-NX64.bin'
            sidecar.write_bytes(self.sidecar())
            cache.write_bytes(b'BMSG' + self.ref(0, 0x880) + self.ref(0x100, 0))
            self.assertEqual(split.scan_file((str(cache), cache.name))[1], {})
            rel, keys, _, _ = split.scan_file((str(sidecar), sidecar.name))
            self.assertEqual(rel, sidecar.name)
            self.assertEqual(len(keys), 2)
            self.assertTrue(all(x[0].startswith('/' + cache.name + '#UE3@') for x in keys.values()))

    def test_malformed_sidecar_keeps_original_error(self):
        with tempfile.TemporaryDirectory() as d, patch.object(split, 'SPILL_DIR', ''):
            p = Path(d) / 'UniShaderBuffer-NX64.upk'
            p.write_bytes(self.sidecar()[:-1])
            with self.assertRaisesRegex(SystemExit, 'reflection array'):
                split.scan_file((str(p), p.name))
