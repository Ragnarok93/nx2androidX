"""BOTW 1.6.0 full-scan acceptance against pinned two-version evidence.

A union cannot prove the exact membership of shared keys in each version.
Require the recorded full-scan count and every 1.6.0-only record; never
use this weaker-than-exact reference to accept a targeted scan.
"""
import re
from collections import defaultdict

TITLE = '01007EF00011E000'
VERSION = 'v786432'
BUILD = '8e9978d50bdd20b4c8395a106c27ffde'
COUNT = 19420
NAMES = ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv')
STAGES = {b'vertex', b'hull', b'domain', b'geometry', b'pixel', b'compute'}


def rows(path):
    return [line for line in path.read_bytes().splitlines() if line and not line.startswith(b'#')]


def read_tables(folder, manual_keys=()):
    lines = rows(folder / NAMES[0])
    if not lines or lines[0] != b'package\tindex\tstage\tdm_ctl_sha16\tsource':
        raise ValueError('invalid shader map header')
    keys, positions = {}, defaultdict(set)
    for line in lines[1:]:
        cols = line.split(b'\t', 4)
        if len(cols) != 5:
            raise ValueError('invalid shader map row')
        package, index, stage, key, source = cols
        if (not package.endswith(b'.bin') or not index.isdigit() or stage not in STAGES or
                not re.fullmatch(rb'[0-9a-f]{16}', key) or not source):
            raise ValueError('invalid shader map entry')
        pos = int(index)
        if key in keys or pos in positions[package]:
            raise ValueError('duplicate shader key or package position')
        keys[key] = stage
        positions[package].add(pos)
    if not keys or any(min(p) != 0 or max(p) != len(p)-1 for p in positions.values()):
        raise ValueError('empty shader map or non-contiguous package positions')
    facts = {}
    for line in rows(folder / NAMES[1]):
        parts = line.split(b'\t', 1)
        if len(parts) != 2 or (parts[0] not in keys and parts[0] not in manual_keys) or parts[0] in facts or not parts[1]:
            raise ValueError('invalid or duplicate shader fact')
        facts[parts[0]] = parts[1]
    pairs = set()
    for line in rows(folder / NAMES[2]):
        parts = tuple(line.split(b'\t'))
        if (len(parts) != 2 or keys.get(parts[0]) != b'vertex' or
                keys.get(parts[1]) != b'pixel' or parts in pairs):
            raise ValueError('invalid or duplicate shader pair')
        pairs.add(parts)
    return keys, facts, pairs


def verify(base, union, selected, expected_count=COUNT):
    manual = base / "shader_facts_manual.tsv"
    manual_keys = {line.split(b"\t", 1)[0] for line in rows(manual)} if manual.is_file() else set()
    old, old_facts, old_pairs = read_tables(base, manual_keys)
    both, both_facts, both_pairs = read_tables(union, manual_keys)
    new, new_facts, new_pairs = read_tables(selected, manual_keys)
    if len(new) != expected_count:
        raise ValueError(f'expected {expected_count} full-scan shaders, found {len(new)}')
    if not old.items() <= both.items() or not new.items() <= both.items() or old.keys() | new.keys() != both.keys():
        raise ValueError('shader keys or stages disagree with the donor union')
    if not old_facts.items() <= both_facts.items() or new_facts != {k: v for k,v in both_facts.items() if k in new or k in manual_keys} or old_facts.keys() | new_facts.keys() != both_facts.keys():
        raise ValueError('shader facts disagree with the donor union')
    if old_pairs | new_pairs != both_pairs:
        raise ValueError('shader pairs disagree with the donor union')
    return len(new)
