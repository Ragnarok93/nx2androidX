"""Verified add-on inventory and previous content retention for standalone updates."""
import contextlib
import os
import re
import shutil
import tempfile
import zipfile
from pathlib import Path, PurePosixPath

from porter.upstream import BuildError


def parse_aoc_metadata(log, application, version):
    records = []
    seen = set()
    for line in log.splitlines():
        if not line.startswith('aoc '):
            continue
        match = re.fullmatch(r'aoc ([0-9A-F]{16}) (\d+) ([0-9A-F]{16}) (\d+)', line)
        if not match:
            raise BuildError('Invalid DLC content metadata.')
        tid, ver, parent, required = match.groups()
        tid, parent, ver, required = int(tid, 16), int(parent, 16), int(ver), int(required)
        if parent != application or not 1 <= tid - application - 0x1000 < 4096:
            raise BuildError(f'DLC {tid:016X} belongs to another game.')
        if required > version:
            raise BuildError(f'DLC {tid:016X} requires game version v{required}; select a compatible game update.')
        if tid in seen:
            raise BuildError(f'Duplicate DLC {tid:016X}.')
        seen.add(tid)
        records.append((tid, ver))
    if not records:
        raise BuildError('No verified DLC metadata in the selected dump.')
    return records


def stage_tree(source, destination):
    """Stable across a directory rename: never use relative symlinks in staging."""
    source, destination = Path(source), Path(destination)
    destination.mkdir(parents=True, exist_ok=True)
    for path in source.iterdir():
        target = destination / path.name
        if path.is_symlink():
            raise BuildError('Unexpected symbolic link in DLC tree.')
        if path.is_dir():
            stage_tree(path, target)
        elif path.is_file():
            try:
                os.link(path, target)
            except OSError:
                shutil.copyfile(path, target)
        else:
            raise BuildError('Unexpected file type in DLC tree.')


def merge_previous_aoc(request, new, destination):
    """Copy only retained add-ons from the original signed APK/verified companion.

    No writes to the installed APK or companion. Keep the extraction cache
    separate, so its key still describes only the newly selected source dumps.
    """
    from porter.upgrade_apk import StoredAsset
    from porter.upstream import nsp

    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    wanted = {str(i) for i in request.old_dlc}
    with tempfile.TemporaryDirectory(prefix='aoc-merge-', dir=destination.parent) as folder:
        stage = Path(folder) / 'aoc'
        stage.mkdir()
        if new:
            for path in Path(new).iterdir():
                if not path.is_dir() or not path.name.isdecimal() or path.name in wanted:
                    raise BuildError('New DLC conflicts with installed content.')
            stage_tree(new, stage)
        with contextlib.ExitStack() as stack:
            archive = stack.enter_context(zipfile.ZipFile(request.old_apk))
            if 'assets/nx2a-data.zip' in archive.namelist():
                entry = archive.getinfo('assets/nx2a-data.zip')
                if entry.compress_type != zipfile.ZIP_STORED:
                    raise BuildError('Original data archive is not seekable; export the original companion first.')
                stream = stack.enter_context(Path(request.old_apk).open('rb'))
                pack = stack.enter_context(zipfile.ZipFile(StoredAsset(stream, entry)))
                entries = []
                seen = set()
                for info in pack.infolist():
                    parts = PurePosixPath(info.filename).parts
                    if len(parts) < 2 or parts[0] != 'aoc':
                        continue
                    if parts[1] not in wanted:
                        continue
                    if (any(x in ('.', '..', '') for x in info.filename.rstrip('/').split('/')) or '\\' in info.filename or
                            info.filename.startswith('/') or info.filename in seen or
                            (info.external_attr >> 16) & 0o170000 == 0o120000):
                        raise BuildError('Unsafe or duplicate path in original DLC archive.')
                    seen.add(info.filename)
                    entries.append((info, parts[1:]))
                need = sum(info.file_size for info, _ in entries)
                if shutil.disk_usage(stage).free < need + (64 << 20):
                    raise BuildError('Not enough space to retain existing DLC.')
                for info, parts in entries:
                    target = stage.joinpath(*parts)
                    if info.is_dir():
                        target.mkdir(parents=True, exist_ok=True)
                    else:
                        target.parent.mkdir(parents=True, exist_ok=True)
                        with pack.open(info) as src, target.open('xb') as out:
                            shutil.copyfileobj(src, out, 1 << 20)
            else:
                if request.old_data is None:
                    raise BuildError('Original companion data is required to retain installed DLC.')
                for index in wanted:
                    old = Path(request.old_data) / 'aoc' / index
                    if not old.is_dir() or old.is_symlink() or any(x.is_symlink() for x in old.rglob('*')):
                        raise BuildError(f'Original companion DLC {index} is missing or unsafe.')
                    stage_tree(old, stage / index)
        # Empty entitlement-only directories are represented in the old manifest.
        for index in wanted:
            (stage / index).mkdir(exist_ok=True)
        nsp.swap_in(stage, destination)
    return destination
