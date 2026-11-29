"""BioShock NVN chunked-zlib caches, adapted from seedds/nxnative 3ea0dd13.

Keep joined bytes on disk: NVN records cross zlib block boundaries. The
caller streams individual shader records into its existing payload spill.
Only the observed version 13 and 28 formats are accepted.
"""
import mmap
import os
import shutil
import struct
import tempfile
import zlib

CTL_MAGIC = bytes.fromhex('34127698')
GFX_MAGIC = bytes.fromhex('78563412')
MAX_BLOCKS = 1 << 20
MAX_RECORD_CODE = 16 << 20


def _read(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise ValueError('truncated shader cache block')
    return data


def records(path, *, scratch=None):
    """Yield (absolute control offset, canonical control bytes, code bytes).

    Validate every compressed block before yielding; bound each inflate and
    temporary disk usage. Unknown layouts fail instead of guessing. The scan
    follows the donor's header/magic/length checks, not block boundaries.
    """
    folder = scratch if scratch is not None else tempfile.gettempdir()
    budget = max(0, shutil.disk_usage(folder).free - (1 << 20))
    with open(path, 'rb') as source, tempfile.TemporaryFile(dir=folder) as joined:
        version, count = struct.unpack('<II', _read(source, 8))
        if version not in (13, 28) or not 1 <= count <= MAX_BLOCKS:
            raise ValueError('unsupported shader cache version or block count')
        limit = 32768 if version == 13 else 16 << 20
        total = 0
        for i in range(count):
            stored, = struct.unpack('<I', _read(source, 4))
            raw = struct.unpack('<I', _read(source, 4))[0] if version == 28 else None
            if not 8 <= stored <= limit + (64 << 10) or (raw is not None and not 1 <= raw <= limit):
                raise ValueError(f'invalid shader cache block {i} length')
            cap = limit if raw is None else raw
            decoder = zlib.decompressobj()
            try:
                data = decoder.decompress(_read(source, stored), cap + 1)
            except zlib.error as e:
                raise ValueError(f'invalid shader cache block {i} zlib stream') from e
            if (not 1 <= len(data) <= cap or not decoder.eof or decoder.unused_data or
                    decoder.unconsumed_tail or (raw is not None and len(data) != raw)):
                raise ValueError(f'invalid shader cache block {i} expanded length or framing')
            total += len(data)
            if total > budget:
                raise OSError('insufficient storage for expanded shader cache')
            joined.write(data)
        if source.read(1):
            raise ValueError('trailing shader cache data')
        joined.flush()
        found = False
        with mmap.mmap(joined.fileno(), 0, access=mmap.ACCESS_READ) as mapped:
            off = 0
            while (c := mapped.find(CTL_MAGIC, off)) >= 0:
                off = c + 4
                if c + 0x708 > total:
                    break
                n, = struct.unpack_from('<I', mapped, c + 0x704)
                start = c - n
                if n < 0x40 or start < 16 or mapped[start:start+4] != GFX_MAGIC:
                    continue
                nctl, ncode = struct.unpack_from('<II', mapped, start - 16)
                if ncode != n or not 0x880 <= nctl <= 0x1000:
                    continue
                if c + nctl > total:
                    raise ValueError(f'truncated record at {c:#x}')
                if n > MAX_RECORD_CODE:
                    raise ValueError(f'oversized shader record at {c:#x}')
                found = True
                yield c, mapped[c:c+0x880], mapped[start:c]
                off = c + nctl
        if not found:
            raise ValueError('shader cache has no NVN records')
