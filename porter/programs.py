"""Strict program inventory protocol; application and program IDs are distinct.

The extractor supplies verified metadata/header rows. These records describe
presence, not proof that a program's executable or RomFS can be extracted.
"""
from dataclasses import dataclass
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
    if selected.source == 'update-only':
        raise ValueError('update-only program needs verified self-contained sections')
    return selected
