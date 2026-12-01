#!/usr/bin/env python3
"""Read-only function identity audit; never enables or emits executable patches."""
import argparse
import hashlib
import json
import struct
from pathlib import Path


TOTK = '277178b7dba1b6d4949a84778d4abc58'
TOTK_FUNCTIONS = {
    0x2db174: (664, '568aa53f9c6cfb840d42343952d0607b8f591bd03371888da644cbff748c16a1'),
    0x2daa20: (856, '7bdc3508ead27be8afedb9ae131f5b84787fd8554014d7a84cffa445dfff560a'),
    0x3e55e0: (2076, '52c8386b11109040366aa12d2bc2495893b58acd0eab2b1e8fbd603654ca0814'),
    0x1fbb50: (956, 'ae7e76274536fcebaad185597bf35b805cc25290e73893eb1759627154390244'),
    0xbe1304: (2236, '06b4cd07e8d1b00273acd822e623077bb88368e4b85183f7ee5d0f279fee1c35'),
    0xd5c24: (504, 'dbff3ac3e5a0cef5da139724cdb066bbff275cbe476afe82b1025246cbd7c18f'),
}
TOTK_SITES = {
    0x2db18c: '09604139', 0x2daa54: '605242bd', 0x2daa6c: '00d8215e',
    0x3e562c: 'c05242bd', 0x3e5638: '00d8215e', 0x1fbc80: '0820201e0a04081f',
    0xbe14a8: '61a24039', 0xd5cc0: '08d0a8524008251e6108241e0401271e',
    0xd5d80: '062940bd', 0x2b36100: 'b6f37097', 0x2b33918: 'de170214',
}
BOTW_SCALE_SITES = {0x1266880: '88ae40f9', 0x126686c: '39000014'}


def containing(image, offset, length):
    matches = [start for start, end in image.functions.items()
               if start <= offset and offset + length <= end]
    if len(matches) != 1:
        raise ValueError(f'no unique complete function for site {offset:#x}')
    return matches[0]


def branch_target(word, offset):
    if word & 0x7c000000 != 0x14000000:
        return None
    immediate = word & 0x03ffffff
    if immediate & 0x02000000:
        immediate -= 0x04000000
    return offset + 4 * immediate


def audit(reference, candidate, sites, known=None):
    """All sites must match. An exception returns no partial recipe."""
    known = known or {}
    mapped = {}
    used = set()
    result = []
    for offset, expected in sorted(sites.items()):
        old = bytes.fromhex(expected)
        if not old or len(old) % 4 or offset % 4:
            raise ValueError('unaligned or empty site')
        if reference.image[offset:offset + len(old)] != old:
            raise ValueError(f'reference original bytes differ at {offset:#x}')
        start = containing(reference, offset, len(old))
        size = reference.functions[start] - start
        digest = reference.fingerprint(start)
        if start in known and known[start] != (size, digest):
            raise ValueError(f'donor fingerprint differs at {start:#x}')
        if start not in mapped:
            if reference.locate(size, [digest]) != start:
                raise ValueError(f'ambiguous reference function {start:#x}')
            dest = candidate.locate(size, [digest])
            if dest in used:
                raise ValueError('candidate function reused')
            used.add(dest)
            mapped[start] = dest
        new_offset = mapped[start] + offset - start
        new = candidate.image[new_offset:new_offset + len(old)]
        if len(new) != len(old):
            raise ValueError('truncated candidate site')
        row = {'reference_offset': hex(offset), 'candidate_offset': hex(new_offset),
               'original_bytes': new.hex(), 'function_sha256': digest}
        # For branch sites, normalize only the displacement. External branch
        # targets must resolve to the same callee identity; local ones must
        # retain the same relative position in the matched function.
        target = branch_target(int.from_bytes(old, 'little'), offset) if len(old) == 4 else None
        if target is not None:
            a, b = int.from_bytes(old, 'little'), int.from_bytes(new, 'little')
            other = branch_target(b, new_offset)
            if other is None or a & 0xfc000000 != b & 0xfc000000:
                raise ValueError(f'branch opcode differs at {new_offset:#x}')
            if start <= target < start + size:
                if other != mapped[start] + target - start:
                    raise ValueError('internal branch target differs')
            elif reference._callee(target) != candidate._callee(other):
                raise ValueError('external branch target differs')
            row['candidate_branch_target'] = hex(other)
        elif new != old:
            raise ValueError(f'candidate original bytes differ at {new_offset:#x}')
        result.append(row)
    if not set(known).issubset(mapped):
        raise ValueError('missing required donor function')
    return result


def load_original(path):
    from nso_syms import load
    from nso_match import Image
    raw = Path(path).read_bytes()
    if len(raw) < 0x100 or raw[:4] != b'NSO0':
        raise ValueError('expected original unmodified main NSO')
    return raw[0x40:0x60].hex()[:32], hashlib.sha256(raw).hexdigest(), Image(load(path), struct.unpack_from('<I', raw, 0x18)[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('profile', choices=('totk-clock', 'botw-scale'))
    parser.add_argument('reference', help='original reviewed main NSO')
    parser.add_argument('candidate', help='original candidate main NSO')
    args = parser.parse_args()
    try:
        ref_id, ref_sha, reference = load_original(args.reference)
        new_id, new_sha, candidate = load_original(args.candidate)
        if args.profile == 'totk-clock':
            if ref_id != TOTK:
                raise ValueError('reference must be TOTK 1.4.3')
            sites, known = TOTK_SITES, TOTK_FUNCTIONS
        else:
            V190 = 'cd57b23fa4bbad65803d9788c01821ee'
            if ref_id != V190:
                raise ValueError('reference must be BOTW 1.9.0')
            sites, known = BOTW_SCALE_SITES, {}
        rows = audit(reference, candidate, sites, known)
    except (ValueError, OSError, ImportError, struct.error) as exc:
        parser.exit(1, f'audit refused: {exc}\n')
    print(json.dumps({'status': 'identity-only-not-authorized', 'profile': args.profile,
                      'reference_build': ref_id, 'reference_sha256': ref_sha,
                      'candidate_build': new_id, 'candidate_sha256': new_sha,
                      'sites': rows}, indent=2))


if __name__ == '__main__':
    main()
