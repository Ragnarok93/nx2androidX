"""Bounded igArchive v13 shader-member reader (Alchemy, Switch NVN).

Format from pinned Peanuts Native shader_split.py. No guest execution, no
archive member paths written to disk. Unmarked members are never spooled.
"""
import lzma
import mmap
import os
import shutil
import struct
import tempfile

MAGIC = b'IGA\x1a'
GLSLC = b'\x91\x68\x86\x19'
BLOCK = 0x8000
MAX_DICTIONARY = 32 << 20
MAX_PACKED = 1 << 20
MAX_NAME = 8192


class Archive:
    def __init__(self, stream):
        self.stream = stream
        self.size = os.fstat(stream.fileno()).st_size
        h = self.read(0, 0x38)
        if h[:4] != MAGIC:
            raise ValueError('igArchive signature')
        version, _, count, sector, _, _, large, medium, small = struct.unpack_from('<9I', h, 4)
        names, names_size = struct.unpack_from('<QI', h, 0x28)
        if version != 13 or not sector or sector & (sector - 1) or sector > 1 << 20:
            raise ValueError('unsupported igArchive version or sector size')
        self.count, self.sector = count, sector
        self.base = 0x38 + 4 * count
        tl = self.base + 16 * count
        tm = tl + 4 * large
        ts = tm + 2 * medium
        if ts + small > self.size or names < ts + small or names_size < 4 * count or names + names_size > self.size:
            raise ValueError('igArchive table bounds')
        self.tables = ((ts, 1, small), (tm, 2, medium), (tl, 4, large))
        self.names, self.names_size = names, names_size

    def read(self, offset, size):
        if offset < 0 or size < 0 or offset + size > self.size:
            raise ValueError('igArchive read outside file')
        self.stream.seek(offset)
        data = self.stream.read(size)
        if len(data) != size:
            raise ValueError('truncated igArchive')
        return data

    def entries(self):
        for i in range(self.count):
            off, _, length, mode = struct.unpack('<4I', self.read(self.base + 16 * i, 16))
            pos, = struct.unpack('<I', self.read(self.names + 4 * i, 4))
            if not 4 * self.count <= pos < self.names_size:
                raise ValueError('igArchive name offset')
            raw = self.read(self.names + pos, min(MAX_NAME, self.names_size - pos))
            parts = raw.split(b'\0', 2)
            if len(parts) != 3 or not parts[1]:
                raise ValueError('igArchive unterminated member name')
            name = parts[1].decode('utf-8', 'replace')
            if off > self.size:
                raise ValueError('igArchive member offset')
            if mode == 0xffffffff:
                if length > self.size - off:
                    raise ValueError('igArchive stored member bounds')
                yield name, off, length, None
                continue
            if mode >> 28 != 2:
                raise ValueError('unsupported igArchive compression')
            table, width, count = self.tables[0 if length <= 0x7f * self.sector else 1 if length <= 0x7fff * self.sector else 2]
            first = mode & 0xfffffff
            blocks = (length + BLOCK - 1) // BLOCK
            if first + blocks > count:
                raise ValueError('igArchive block table bounds')
            yield name, off, length, (table + width * first, width)

    def chunks(self, off, length, blocks):
        if blocks is None:
            for at in range(0, length, BLOCK):
                yield self.read(off + at, min(BLOCK, length - at))
            return
        table, width = blocks
        top = 1 << (8 * width - 1)
        for i, at in enumerate(range(0, length, BLOCK)):
            v = int.from_bytes(self.read(table + i * width, width), 'little')
            pos = off + (v & (top - 1)) * self.sector
            want = min(BLOCK, length - at)
            if not v & top:
                yield self.read(pos, want)
                continue
            n, prop, dictionary = struct.unpack('<IBI', self.read(pos, 9))
            if not 0 < n <= MAX_PACKED or prop >= 225 or dictionary > MAX_DICTIONARY:
                raise ValueError('igArchive LZMA limits')
            filt = dict(id=lzma.FILTER_LZMA1, dict_size=max(dictionary, 4096),
                        lc=prop % 9, lp=prop // 9 % 5, pb=prop // 45)
            try:
                decoder = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=[filt])
                data = decoder.decompress(self.read(pos + 9, n), max_length=want + 1)
            except (lzma.LZMAError, ValueError) as exc:
                raise ValueError('igArchive invalid LZMA block') from exc
            # Raw LZMA blocks may omit the end marker. Accept exactly the
            # declared decoded length, but not excess output or trailing streams.
            if len(data) != want or decoder.unused_data or (not decoder.eof and not decoder.needs_input):
                raise ValueError('igArchive LZMA output length or framing')
            yield data


def shader_members(path, scratch=None):
    """Yield (name, temporary mmap), valid until the iterator advances.

    Inspect every member; materialize only GLSLC candidates, in a second pass.
    Dictionary and block limits are conservative Android build policies.
    """
    with open(path, 'rb') as stream:
        archive = Archive(stream)
        for name, off, length, blocks in archive.entries():
            tail, candidate = b'', False
            for chunk in archive.chunks(off, length, blocks):
                candidate |= GLSLC in tail + chunk
                tail = chunk[-3:]
            if not candidate:
                continue
            directory = scratch or tempfile.gettempdir()
            if shutil.disk_usage(directory).free < length + (1 << 20):
                raise OSError('insufficient igArchive scratch storage')
            with tempfile.TemporaryFile(dir=directory) as tmp:
                for chunk in archive.chunks(off, length, blocks):
                    tmp.write(chunk)
                tmp.flush()
                with mmap.mmap(tmp.fileno(), 0, access=mmap.ACCESS_READ) as data:
                    yield name, data
