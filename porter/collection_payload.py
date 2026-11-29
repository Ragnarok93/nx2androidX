"""Seal trusted local build products and assemble a relocatable collection tree.

Receipts detect stale or damaged products, not malicious producers. A collection
is not yet an installable APK. No save data or mutable runtime state is imported.
"""
from contextlib import nullcontext
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import tempfile
import zipfile

from porter import collection, runtime_identity

RECEIPT = 'collection-product.json'
MANIFEST = 'nx2a-collection.json'
BLOCK = 1 << 20


def _json_bytes(value):
    return (json.dumps(value, sort_keys=True, separators=(',', ':')) + '\n').encode('utf-8')


def _files(root):
    if root.is_symlink() or not root.is_dir():
        raise ValueError('collection product must be a real directory')
    result = {}
    for directory, dirs, names in os.walk(root, followlinks=False):
        parent = Path(directory)
        for name in dirs:
            path = parent / name
            if path.is_symlink():
                raise ValueError('collection product contains a directory symlink')
            if parent == root and name in ('save', 'saves', 'temp'):
                raise ValueError('collection product contains mutable runtime state')
        for name in names:
            path = parent / name
            relative = path.relative_to(root).as_posix()
            if relative == RECEIPT:
                continue
            if '\\' in relative or ':' in relative or not stat.S_ISREG(path.stat().st_mode):
                raise ValueError('invalid collection payload file')
            result[relative] = path
    return result


def _digest(path, target=None, *, sink=None):
    digest, size = hashlib.sha256(), 0
    with path.open('rb') as src:
        before = os.fstat(src.fileno())
        if not stat.S_ISREG(before.st_mode):
            raise ValueError('collection payload is not a regular file')
        if target is not None:
            target.parent.mkdir(parents=True, exist_ok=True)
        with (target.open('xb') if target is not None else nullcontext(sink)) as dst:
            while chunk := src.read(BLOCK):
                digest.update(chunk)
                size += len(chunk)
                if dst is not None:
                    dst.write(chunk)
        after = os.fstat(src.fileno())
        if (before.st_size, before.st_mtime_ns, before.st_ctime_ns) != (after.st_size, after.st_mtime_ns, after.st_ctime_ns) or size != before.st_size:
            raise ValueError('collection payload changed during read')
    return {'size': size, 'sha256': digest.hexdigest()}


def _validate(root, files):
    required = {'nx2a-data.json', 'env.txt', 'host/libdmplay.so', 'mods/main.patched.bin',
                'mods/main.fixups.tsv', 'mods/build_src.sha256'}
    if not required <= files.keys() or any(files[p]['size'] == 0 for p in required):
        raise ValueError('collection product lacks required runtime or rewritten modules')
    identity = runtime_identity.read_identity(root / 'host/libdmplay.so')
    meta = json.loads((root / 'nx2a-data.json').read_text(encoding='utf-8'))
    if not isinstance(meta, dict) or meta.get('host') != 'host/libdmplay.so' or meta.get('romfs_at'):
        raise ValueError('collection product is not a relocatable player pack')
    if identity['program_id'] != meta.get('title_id') or identity['profile_h'] != meta.get('profile_h'):
        raise ValueError('compiled runtime program/profile identity differs from manifest')
    meta['runtime_identity'] = identity
    if meta.get('graphics') != 'gl' and not files.get('shaders.dmsv', {}).get('size'):
        raise ValueError('collection product lacks required shader bundle')
    for prefix, key in (('aoc', 'dlc'), ('sysdata', 'sysdata')):
        declared = meta.get(key, [])
        if not isinstance(declared, list):
            raise ValueError('invalid collection content list')
        actual = {p.split('/')[1] for p in files if p.startswith(prefix + '/') and len(p.split('/')) >= 3}
        if set(map(str, declared)) != actual:
            raise ValueError(f'collection product {prefix} content differs from manifest')
    return meta


def seal(root):
    """Record the exact bytes of a completed trusted porter product."""
    root = Path(root)
    files = {name: _digest(path) for name, path in _files(root).items()}
    _validate(root, files)
    receipt = {'schema': 1, 'files': files}
    with tempfile.NamedTemporaryFile(dir=root, prefix='.seal-', delete=False) as stream:
        tmp = Path(stream.name)
        try:
            stream.write(_json_bytes(receipt))
        except BaseException:
            tmp.unlink(missing_ok=True)
            raise
    try:
        tmp.replace(root / RECEIPT)
    finally:
        tmp.unlink(missing_ok=True)
    return receipt


def _inspect(plan, inputs, player_api_revision, destination):
    if destination.exists() or destination.is_symlink():
        raise FileExistsError(destination)
    if set(inputs) != {p.program for p in plan.programs}:
        raise ValueError('collection payload roster does not match plan')
    roots = {pid: Path(path) for pid, path in inputs.items()}
    if any(destination.resolve().is_relative_to(root.resolve()) for root in roots.values()):
        raise ValueError('collection destination is inside a product')
    products, members, common_dlc, system = {}, {}, None, {}
    for p in plan.programs:
        src = roots[p.program]
        paths = _files(src)
        receipt = json.loads((src / RECEIPT).read_text(encoding='utf-8'))
        expected = receipt.get('files') if isinstance(receipt, dict) and receipt.get('schema') == 1 else None
        if not isinstance(expected, dict) or paths.keys() != expected.keys():
            raise ValueError('collection payload differs from sealed file inventory')
        for name, path in paths.items():
            record = expected[name]
            if not isinstance(record, dict) or type(record.get('size')) is not int or record['size'] != path.stat().st_size:
                raise ValueError('collection payload size differs from sealed receipt')
        products[p.program] = _validate(src, expected)
        dlc = {name: value for name, value in expected.items() if name.startswith('aoc/')}
        if common_dlc is not None and common_dlc != dlc:
            raise ValueError('collection programs contain different DLC payloads')
        common_dlc = dlc
        for name, value in expected.items():
            if name.startswith('sysdata/'):
                if name in system and system[name] != value:
                    raise ValueError('collection programs contain conflicting system data')
                system[name] = value
        members[p.program] = (paths, expected, _json_bytes(receipt))
    manifest = collection.manifest(plan, products, player_api_revision)
    commits = {p['runtime_identity']['source_commit'] for p in products.values()}
    if len(commits) != 1:
        raise ValueError('collection programs use different runtime source commits')
    manifest['runtime_source_commit'] = next(iter(commits))
    for entry in manifest['programs']:
        entry['payload_key'] = hashlib.sha256(members[int(entry['program_id'], 16)][2]).hexdigest()
        entry['runtime_identity'] = products[int(entry['program_id'], 16)]['runtime_identity']
    destination.parent.mkdir(parents=True, exist_ok=True)
    return manifest, members


def _publish(staged, destination):
    if destination.exists() or destination.is_symlink():
        raise FileExistsError(destination)
    staged.rename(destination)


def assemble(plan, inputs, player_api_revision, destination):
    """Materialize verified bytes, then publish a new collection by rename.

    Only trusted porter workspaces are inputs; file symlinks are read as bytes
    for Android's private staging fallback. No source links survive publication.
    The destination parent must be controlled by the caller. Never replace an
    existing collection; upgrade/migration is a separate transaction.
    """
    destination = Path(destination)
    manifest, members = _inspect(plan, inputs, player_api_revision, destination)
    # Conservative estimate includes a filesystem metadata allowance; actual
    # free space may still change or be subject to quota during the operation.
    required = len(_json_bytes(manifest)) + BLOCK
    for paths, expected, receipt in members.values():
        required += len(receipt) + sum(r['size'] + 4096 for r in expected.values())
    free = shutil.disk_usage(destination.parent).free
    if free < required:
        raise OSError(f'insufficient collection staging storage: need {required} bytes, free {free}')
    staged = Path(tempfile.mkdtemp(dir=destination.parent, prefix=f'.{destination.name}.partial-'))
    try:
        for p in plan.programs:
            paths, expected, receipt = members[p.program]
            dst = staged / p.root
            for name, path in paths.items():
                if _digest(path, dst / name) != expected[name]:
                    raise ValueError('collection payload bytes differ from sealed receipt')
            (dst / RECEIPT).write_bytes(receipt)
        (staged / MANIFEST).write_bytes(_json_bytes(manifest))
        _publish(staged, destination)
        return manifest
    finally:
        if staged.exists():
            shutil.rmtree(staged)


class _BudgetWriter:
    """Bound writes including ZIP headers and central directory, not just data."""
    def __init__(self, stream, limit):
        self.stream, self.limit = stream, limit

    def __getattr__(self, name):
        return getattr(self.stream, name)

    def write(self, data):
        if self.stream.tell() + len(data) > self.limit:
            raise ValueError('collection archive exceeds output byte budget')
        return self.stream.write(data)


def write_archive(plan, inputs, player_api_revision, destination, byte_limit):
    """Stream a verified inner data ZIP directly from sealed products.

    No duplicate uncompressed tree. ZIP64 is allowed inside the APK asset;
    the caller must supply the remaining classic outer APK asset budget.
    This does not generate or sign an APK. Inputs and destination parent must
    remain under the trusted caller's control during assembly.
    """
    if type(byte_limit) is not int or byte_limit <= 0:
        raise ValueError('invalid collection archive byte budget')
    destination = Path(destination)
    manifest, members = _inspect(plan, inputs, player_api_revision, destination)
    free = shutil.disk_usage(destination.parent).free
    limit = min(byte_limit, free - BLOCK)
    if limit <= 0:
        raise OSError('insufficient collection archive storage')
    with tempfile.NamedTemporaryFile(dir=destination.parent, prefix=f'.{destination.name}.partial-', delete=False) as stream:
        staged = Path(stream.name)
        try:
            with zipfile.ZipFile(_BudgetWriter(stream, limit), 'w', compression=zipfile.ZIP_DEFLATED,
                                 compresslevel=1, allowZip64=True) as zf:
                for p in plan.programs:
                    paths, expected, receipt = members[p.program]
                    for name, path in sorted(paths.items()):
                        info = zipfile.ZipInfo(p.root + '/' + name)
                        info.compress_type = zipfile.ZIP_DEFLATED
                        info._compresslevel = 1
                        info.file_size = expected[name]['size']
                        with zf.open(info, 'w') as sink:
                            if _digest(path, sink=sink) != expected[name]:
                                raise ValueError('collection payload bytes differ from sealed receipt')
                    zf.writestr(p.root + '/' + RECEIPT, receipt)
                zf.writestr(MANIFEST, _json_bytes(manifest))
            stream.flush()
            stream.close()
            _publish(staged, destination)
            return manifest
        finally:
            staged.unlink(missing_ok=True)
