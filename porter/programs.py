"""Strict program inventory protocol; application and program IDs are distinct.

The extractor supplies verified metadata/header rows. These records describe
presence, not proof that a program's executable or RomFS can be extracted.
"""
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re


@dataclass(frozen=True)
class ProgramSelection:
    application: int
    program: int
    version: int
    source: str

    @property
    def index(self):
        return self.program - self.application


_ROW = re.compile(r'program ([0-9A-F]{16}) ([0-9]{1,10}) ([0-9A-F]{16}) (base|patched|base-only|update-only)')


def parse_inventory(output, application):
    """Parse complete version snapshots, refusing ambiguous or incomplete rows."""
    if not 0 < application <= 0xffffffffffffffff or application & 0xfff:
        raise ValueError('invalid application ID')
    versions = {}
    for line in output.splitlines():
        if line.startswith('[RED]'):
            raise ValueError('program metadata reported an error')
        if not line.startswith('program '):
            continue
        match = _ROW.fullmatch(line)
        if not match:
            raise ValueError('malformed program metadata row')
        app, version, pid, source = match.groups()
        version, pid = int(version), int(pid, 16)
        if int(app, 16) != application or not 0 <= pid - application <= 255:
            raise ValueError('unrelated program or invalid program index')
        if version > 0xffffffff or (version == 0) != (source == 'base'):
            raise ValueError('invalid program metadata version/source')
        rows = versions.setdefault(version, {})
        if pid in rows:
            raise ValueError('duplicate program metadata row')
        rows[pid] = ProgramSelection(application, pid, version, source)
    base = versions.get(0, {})
    if application not in base:
        raise ValueError('program inventory is missing the base launcher')
    for version, rows in versions.items():
        if not version:
            continue
        if not base.keys() <= rows.keys():
            raise ValueError('incomplete program snapshot for update version')
        for pid, selection in rows.items():
            if (pid in base) != (selection.source in ('patched', 'base-only')):
                raise ValueError('program source disagrees with base inventory')
    return {v: dict(sorted(rows.items())) for v, rows in sorted(versions.items())}


def select_program(inventory, version, program):
    """Select an exact version and program without falling back to its launcher."""
    if version not in inventory:
        raise ValueError(f'content version {version} not present')
    selected = inventory[version].get(program)
    if selected is None:
        raise ValueError(f'program {program:016X} not present at version {version}')
    # Update-only is a candidate; only native extraction can prove its
    # section independence. verify_receipt requires that proof.
    return selected


def _validate_selection(selection):
    if (not 0 < selection.application <= 0xffffffffffffffff or
            selection.application & 0xfff or
            not 0 <= selection.index <= 255 or
            not 0 <= selection.version <= 0xffffffff):
        raise ValueError('invalid program selection identity')
    if selection.source not in ('base', 'patched', 'base-only', 'update-only') or (
            (selection.version == 0) != (selection.source == 'base')):
        raise ValueError('invalid program selection version/source')


def _validate_sources(selection, base, update, merged):
    if base is None or base == '-':
        raise ValueError('base source required')
    if merged and update is not None:
        raise ValueError('merged selection must not have a separate update source')
    if update == '-':
        raise ValueError('use None for an absent update source')
    if selection is not None:
        _validate_selection(selection)
        if selection.version and not merged and update is None:
            raise ValueError('nonzero content version requires an update source')


def inventory_args(nx, keys, base, update=None, *, merged=False):
    """Build an explicit native inventory request, not the legacy auto-pick path."""
    _validate_sources(None, base, update, merged)
    if update is not None and Path(base).resolve() == Path(update).resolve():
        raise ValueError('base and separate update must be distinct sources')
    return [nx, keys, '--program-meta', base] + ([] if merged else [update if update is not None else '-'])


def extraction_args(nx, keys, base, update, out, selection, *, merged=False, cmp_dir=None):
    """Use the exact selection for extraction, manifest or verification calls."""
    _validate_sources(selection, base, update, merged)
    if update is not None and Path(base).resolve() == Path(update).resolve():
        raise ValueError('base and separate update must be distinct sources')
    prefix = ([nx, keys, '--merged', base, out] if merged else
              [nx, keys, '--program-extract', base, update if update is not None else '-', out])
    return prefix + ([cmp_dir] if cmp_dir is not None else []) + [
        '--version', str(selection.version), '--program', f'{selection.program:016X}']


def cache_dir(root, selection):
    """New namespace; never adopt an application-only legacy extraction."""
    _validate_selection(selection)
    return Path(root) / 'programs' / f'{selection.application:016X}' / f'{selection.program:016X}' / f'v{selection.version}'


def source_digest(path):
    """Hash exact bytes in bounded memory; callers may reuse within one operation.

    Reject observable changes during the read. A digest is not a substitute for
    the extractor's CNMT, section integrity and executable build-ID checks.
    """
    def identity(st):
        return st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        before = identity(os.fstat(stream.fileno()))
        while chunk := stream.read(1024 * 1024):
            digest.update(chunk)
        if before != identity(os.fstat(stream.fileno())) or before != identity(Path(path).stat()):
            raise ValueError('source changed while computing its digest')
    return digest.hexdigest()


def cache_identity(selection, base_digest, update_digest, extractor_digest, *, merged=False):
    """Content-addressed receipt key; digests must describe the actual inputs.

    No stat-only legacy key or version-only stamp can match this schema.
    Callers must verify output and successful extraction before publishing it.
    """
    _validate_sources(selection, base_digest, update_digest, merged)
    def checked(value):
        if not isinstance(value, str) or not re.fullmatch(r'[0-9a-fA-F]{64}', value):
            raise ValueError('expected SHA-256 content digest')
        return value.lower()
    fields = ['program-extract-v1', selection.application, selection.program,
              selection.version, selection.source, 'merged' if merged else 'separate',
              checked(base_digest), checked(update_digest) if update_digest is not None else None,
              checked(extractor_digest)]
    return hashlib.sha256(json.dumps(fields, separators=(',', ':')).encode('ascii')).hexdigest()


def verify_receipt(output, selection):
    """Validate identity after a successful native exit, before publishing output.

    The identity receipt alone does not establish successful extraction, shader
    compatibility, full filesystem integrity or executable build IDs.
    """
    _validate_selection(selection)
    lines = output.splitlines()
    if any(line.startswith('[RED]') for line in lines):
        raise ValueError('extractor reported an error')
    selected = [line for line in lines if line.startswith('selected program ')]
    expected = f'selected program {selection.program:016X} content version v{selection.version}'
    titles = [line for line in lines if line.startswith('title ')]
    title = f'title {selection.program:016x}'
    if selection.source in ('patched', 'update-only'):
        title += f', update {selection.program:016x}'
    proof = [line for line in lines if line.startswith('self-contained update program ')]
    expected_proof = ([f'self-contained update program {selection.program:016X}']
                      if selection.source == 'update-only' else [])
    if selected != [expected] or titles != [title] or proof != expected_proof:
        raise ValueError('missing, ambiguous or mismatched program extraction receipt')
