"""Reviewed BOTW 1.6.0 acquire-ordering correction (Peanuts Native eb40bc6b)."""
import struct

TITLE = '01007EF00011E000'
BUILD = '8e9978d50bdd20b4c8395a106c27ffde'
KNOWN = frozenset((0x13a0068, 0x13a0784))
REASON = 'BOTW 1.6.0 lock acquire: ldxr to ldaxr'


def lock_cuts(image, ranges):
    """Recognize only unfenced exclusive test-and-set loops in code ranges."""
    cuts = []
    previous_end = 0
    for start, end in ranges:
        if not (previous_end <= start <= end <= len(image)) or (start | end) & 3:
            raise ValueError('invalid code range')
        previous_end = end
        for off in range(start, end - 12, 4):
            w, = struct.unpack_from('<I', image, off)
            if w & 0xbffffc00 != 0x885f7c00:
                continue
            c1, st, c2 = struct.unpack_from('<3I', image, off+4)
            rt, rn, rs, value = w & 31, (w >> 5) & 31, (st >> 16) & 31, st & 31
            width = (w >> 30) & 1
            if (rt == 31 or value == 31 or rs == 31 or rt in (rn, value) or
                    rs in (rn, value) or (st >> 5) & 31 != rn or
                    st & 0xbfe0fc00 != 0x88007c00 or (st >> 30) & 1 != width):
                continue
            if c1 != 0x35000000 | width << 31 | 0x7ffff << 5 | rt:
                continue
            # STXR writes a zero-extended W status. Either branch width is safe.
            if c2 & 0x7fffffff != 0x35000000 | 0x7fffd << 5 | rs:
                continue
            if off+20 <= end and struct.unpack_from('<I', image, off+16)[0] in (0xd5033bbf, 0xd50339bf, 0xd5033fbf, 0xd5033f9f):
                continue
            cuts.append((off, struct.pack('<I', w).hex(), struct.pack('<I', w | 0x8000).hex(), REASON))
    return cuts


def reviewed_cuts(build, image, ranges):
    if build != BUILD:
        return []
    cuts = lock_cuts(image, ranges)
    if not KNOWN <= {row[0] for row in cuts}:
        raise ValueError('BOTW 1.6.0: reviewed queue lock sites missing; refusing unverified rewrite')
    return cuts


def prepare_patch(main, output, tools):
    """Generate exact-byte CUTS before the ordinary rewrite copies code windows."""
    import importlib.util
    from pathlib import Path
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
    from porter import fpslocker

    main, output = Path(main), Path(output)
    with main.open('rb') as f:
        head = f.read(0x50)
    if head[:4] != b'NSO0' or head[0x40:0x50].hex() != BUILD:
        return 0
    image, build = fpslocker.nso_image(main)
    text_end, = struct.unpack_from('<I', head, 0x18)
    spec = importlib.util.spec_from_file_location('botw_nso_code', Path(tools) / 'nso_code.py')
    nso_code = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(nso_code)
    blocks = nso_code.data_blocks(image, text_end, Cs(CS_ARCH_ARM64, CS_MODE_ARM))
    ranges = list(zip([0] + [e for _, e in blocks], [s for s, _ in blocks] + [text_end]))
    cuts = reviewed_cuts(build, image, ranges)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text('# Reviewed BOTW 1.6.0 acquire-ordering cuts; Peanuts Native eb40bc6b\n'
                      + 'CUTS = {' + repr(BUILD) + ': ' + repr(cuts) + '}\n', encoding='utf-8')
    return len(cuts)
