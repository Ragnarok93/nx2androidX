"""Read collection identity from the actual mapped portions of an Android ELF.

This is build provenance, not authentication of an untrusted executable.
"""
import re
import struct
import os

BLOCK = 1 << 20
SOURCE = re.compile(rb'\[identity\] runtime_git_commit=([0-9a-f]{40}) runtime_elf_build_id=%s')
PROFILE = re.compile(rb'\[identity\] runtime_program_id=([0-9A-F]{16}) runtime_profile_sha256=([0-9a-f]{64})[\x00\n]')


def read_identity(path):
    """Require a mapped GNU build ID and unique compiled source/profile stamps."""
    with path.open('rb') as stream:
        size = os.fstat(stream.fileno()).st_size

        def read_at(offset, count):
            if offset > size or count > size - offset:
                raise ValueError('runtime ELF range exceeds file size')
            stream.seek(offset)
            result = stream.read(count)
            if len(result) != count:
                raise ValueError('truncated runtime ELF')
            return result

        header = read_at(0, 64)
        if (header[:7] != b'\x7fELF\x02\x01\x01' or
                struct.unpack_from('<HHI', header, 16) != (3, 183, 1)):
            raise ValueError('collection host is not an AArch64 shared ELF')
        phoff = struct.unpack_from('<Q', header, 32)[0]
        ehsize, entsize, count = struct.unpack_from('<HHH', header, 52)
        if ehsize != 64 or entsize != 56 or not 1 <= count <= 4096 or phoff < 64:
            raise ValueError('invalid runtime ELF program headers')
        loads, notes = [], []
        for kind, flags, offset, addr, _, length, memsize, _ in struct.iter_unpack(
                '<IIQQQQQQ', read_at(phoff, entsize * count)):
            if kind not in (1, 4):
                continue
            if offset > size or length > size - offset or (kind == 1 and length > memsize):
                raise ValueError('invalid runtime ELF segment bounds')
            if kind == 1 and flags & 4:
                loads.append((offset, addr, length))
            elif kind == 4:
                notes.append((offset, addr, length))
        ids = set()
        for offset, addr, length in notes:
            if not any(start <= offset and offset - start + length <= span and
                       addr - virtual == offset - start for start, virtual, span in loads):
                continue  # The runtime itself cannot read an unmapped note.
            if length > BLOCK:
                raise ValueError('oversized runtime ELF note segment')
            data = read_at(offset, length)
            at = 0
            while at + 12 <= len(data):
                namesz, descsz, kind = struct.unpack_from('<III', data, at)
                at += 12
                desc = at + ((namesz + 3) & ~3)
                end = desc + ((descsz + 3) & ~3)
                if end > len(data):
                    raise ValueError('truncated runtime ELF note')
                if kind == 3 and namesz == 4 and data[at:at+4] == b'GNU\0':
                    if not 1 <= descsz <= 64:
                        raise ValueError('invalid runtime GNU build ID')
                    ids.add(data[desc:desc+descsz].hex())
                at = end
            if any(data[at:]):
                raise ValueError('truncated runtime ELF note header')
        if len(ids) != 1:
            raise ValueError('missing or ambiguous runtime GNU build ID')
        sources, profiles = set(), set()
        for offset, _, length in loads:
            tail = b''
            for at in range(0, length, BLOCK):
                data = tail + read_at(offset + at, min(BLOCK, length - at))
                # Both complete stamps fit inside the overlap.
                sources.update(SOURCE.findall(data))
                profiles.update(PROFILE.findall(data))
                tail = data[-256:]
        if len(sources) != 1 or len(profiles) != 1:
            raise ValueError('missing or ambiguous compiled runtime identity')
        program, profile = next(iter(profiles))
        return dict(source_commit=next(iter(sources)).decode('ascii'),
                    elf_build_id=next(iter(ids)), program_id=program.decode('ascii'),
                    profile_h=profile.decode('ascii'))
