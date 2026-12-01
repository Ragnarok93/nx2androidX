#!/usr/bin/env python3
"""Validate the exact TOTK 1.4.3 visibility shader in a local build.

Read-only: emit hashes and validation results, never game code or SPIR-V.
The structural check is not a proof of gameplay semantics.
"""
import argparse
import hashlib
import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

KEY = '1eee2726aae7493e'
CODE_SHA256 = 'f5f4d23149565acd852f6b7091f64cc8cb3aa019ccb33ba3f88ced62c6d1ff7b'
ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / 'nxnative/dm'


def instructions(blob):
    if len(blob) < 20 or len(blob) % 4:
        raise ValueError('invalid SPIR-V length')
    words = struct.unpack(f'<{len(blob)//4}I', blob)
    if words[0] != 0x07230203:
        raise ValueError('invalid SPIR-V magic')
    i = 5
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 0xffff
        if not n or i+n > len(words):
            raise ValueError('invalid SPIR-V instruction length')
        yield op, words[i+1:i+n]
        i += n


def inspect_spirv(blob):
    ops = list(instructions(blob))
    if not any(op == 15 and len(a) >= 3 and a[0] == 0 for op,a in ops):
        raise ValueError('missing vertex entry point')
    uints = {a[0] for op,a in ops if op == 21 and len(a) == 3 and a[1:] == (32,0)}
    vectors = {a[0] for op,a in ops if op == 23 and len(a) == 3 and a[1] in uints and a[2] == 4}
    zeros = {a[1] for op,a in ops if op == 43 and len(a) == 3 and a[0] in uints and a[2] == 0}
    ones = {a[1] for op,a in ops if op == 43 and len(a) == 3 and a[0] in uints and a[2] == 1}
    masks = {a[1] for op,a in ops if op == 44 and len(a) == 6 and a[0] in vectors
             and a[2] in ones and all(v in zeros for v in a[3:])}
    lanes = {a[0] for op,a in ops if op == 71 and len(a) == 3 and a[1:] == (11,41)}
    if any(op == 339 or (op == 61 and len(a) >= 3 and a[2] in lanes) for op,a in ops):
        raise ValueError('residual subgroup ballot or direct lane-ID load')
    result = dict(zero_copies=sum(op == 83 and len(a) == 3 and a[0] in uints and a[2] in zeros for op,a in ops),
                  mask_copies=sum(op == 83 and len(a) == 3 and a[0] in vectors and a[2] in masks for op,a in ops),
                  atomic_iadds=sum(op == 234 and len(a) == 6 for op,a in ops))
    if not all(result.values()):
        raise ValueError('missing singleton constants/copies or atomic add')
    return result


def package_record(path, index):
    """Read the package record by declared lengths, without mapping the whole package."""
    with Path(path).open('rb') as f:
        size = f.seek(0, 2)
        f.seek(0)
        for i in range(index+1):
            head = f.read(0x38)
            if len(head) != 0x38 or head[:8] != b'BTCDBTCD':
                raise ValueError('invalid shader package record')
            nc, nk = struct.unpack_from('<2I', head, 0x28)
            if nc < 0x760 or nk < 0x34 or nc+nk > size-f.tell():
                raise ValueError('truncated shader package record')
            if i == index:
                code, ctl = f.read(nk), f.read(nc)
                if code[:4] != bytes.fromhex('78563412') or ctl[:4] != bytes.fromhex('34127698'):
                    raise ValueError('wrong shader code/control magic')
                return code, ctl
            f.seek(nc+nk, 1)
    raise ValueError('missing shader record')


def audit(pkg, bundle, validator):
    sys.path[:0] = [str(DM/'gfx/tools'), str(DM/'android/tools')]
    from shader_stage import key_control, sph_stage
    from dmsv import Bundle
    # Exact registered 1.4.3 table: vs_layout.bin, record 66. Read the
    # table rather than silently assuming the same record in another build.
    table = DM/'games/0100F2C0115B6000/shader_map.tsv'
    rows = [line.split('\t',4) for line in table.read_text().splitlines() if line and not line.startswith('#')]
    matches = [r for r in rows if len(r)==5 and r[3]==KEY]
    if len(matches)!=1 or matches[0][:3]!=['vs_layout.bin','66','vertex']:
        raise ValueError('registered visibility shader location changed')
    code, ctl = package_record(Path(pkg)/'vs_layout.bin', 66)
    if sph_stage(code)!='vs' or hashlib.sha256(key_control(ctl)+code).hexdigest()[:16]!=KEY:
        raise ValueError('source shader key or stage differs')
    digest = hashlib.sha256(code[0x30:]).hexdigest()
    if digest!=CODE_SHA256:
        raise ValueError('translator input code hash differs (or merged vertex input); review before acceptance')
    with Bundle(bundle) as b:
        entries = [e for e in b.entries if e[0]==int(KEY,16)]
        if len(entries)!=1 or entries[0][1]!=0:
            raise ValueError('missing, duplicated or non-vertex visibility shader in bundle')
        spv = b.spv(entries[0])
    counts = inspect_spirv(spv)
    with tempfile.TemporaryDirectory(prefix='zelda-visibility-') as tmp:
        path = Path(tmp)/'shader.spv'; path.write_bytes(spv)
        subprocess.run([validator,'--target-env','vulkan1.3',str(path)],check=True,timeout=60)
    return dict(shader=KEY, source_sha256=digest, spirv_sha256=hashlib.sha256(spv).hexdigest(),
                target='vulkan1.3', validator='passed', structure=counts,
                status='module-verified-not-gameplay-accepted')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('package',help='local full shader package directory')
    ap.add_argument('bundle',help='local shaders.dmsv from the same build')
    ap.add_argument('--spirv-val',default='spirv-val')
    a = ap.parse_args()
    try:
        result = audit(a.package,a.bundle,a.spirv_val)
    except (OSError, ValueError, RuntimeError, ImportError, subprocess.SubprocessError) as exc:
        ap.exit(1,f'visibility audit refused: {exc}\n')
    print(json.dumps(result,indent=2))


if __name__ == '__main__':
    main()
