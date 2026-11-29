"""Verify existing GLSLC outputs against a registered profile's capture names.

The native capture hook names a file by FNV-1a64 of its complete contents.
The filename is a content check, not an authenticity or entitlement proof.
"""
import hashlib
import re
import stat
import struct
from pathlib import Path

MAX_FILE = 64 << 20  # existing native hle_glslc capture bound
MAX_TOTAL = 256 << 20  # Android export admission policy


def verify(directory, expected):
    directory = Path(directory)
    expected = set(expected or ())
    if not expected or any(not re.fullmatch(r'[0-9a-f]{16}\.glslc', n) for n in expected):
        raise ValueError('profile has no exact GLSLC capture inventory')
    if directory.is_symlink() or not directory.is_dir():
        raise ValueError(f'missing regular GLSLC capture directory: {directory}')
    actual = {p.name for p in directory.iterdir() if p.name.endswith('.glslc')}
    if actual != expected:
        raise ValueError(f'GLSLC capture inventory mismatch: missing {sorted(expected-actual)}, extra {sorted(actual-expected)}')
    total = 0
    receipt = []
    for name in sorted(expected):
        path = directory / name
        before = path.lstat()
        if not stat.S_ISREG(before.st_mode):
            raise ValueError(f'{name}: not a regular capture file')
        total += before.st_size
        if not 0x48 <= before.st_size <= MAX_FILE or total > MAX_TOTAL:
            raise ValueError(f'{name}: capture length outside admission limits')
        digest = hashlib.sha256()
        fnv = 0xcbf29ce484222325
        length = 0
        with path.open('rb') as stream:
            header = stream.read(0x48)
            if len(header) != 0x48 or header[:4] != b'\x91\x68\x86\x19' or struct.unpack_from('<I', header, 0x44)[0] != before.st_size:
                raise ValueError(f'{name}: invalid GLSLC header or length')
            chunk = header
            while chunk:
                length += len(chunk)
                if length > before.st_size:
                    raise ValueError(f'{name}: capture length changed')
                digest.update(chunk)
                for byte in chunk:
                    fnv = ((fnv ^ byte) * 0x100000001b3) & 0xffffffffffffffff
                chunk = stream.read(1 << 20)
        after = path.lstat()
        if length != before.st_size or (before.st_dev, before.st_ino, before.st_size, before.st_mtime_ns, before.st_ctime_ns) != (after.st_dev, after.st_ino, after.st_size, after.st_mtime_ns, after.st_ctime_ns):
            raise ValueError(f'{name}: capture changed during verification')
        if name != f'{fnv:016x}.glslc':
            raise ValueError(f'{name}: capture content hash mismatch')
        receipt.append((name, length, digest.hexdigest()))
    return tuple(receipt)
