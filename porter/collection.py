"""Collection packaging contract, independent of Android runtime switching.

Inputs must come from verified CNMT discovery and completed program builds.
A manifest validates metadata identity, not the bytes of the staged products.
"""
from dataclasses import dataclass
import hashlib
import json
import re


@dataclass(frozen=True)
class Program:
    index: int
    program: int
    source: str

    @property
    def root(self):
        return f'programs/{self.program:016X}'


@dataclass(frozen=True)
class Plan:
    application: int
    version: int
    programs: tuple


def plan(inventory, application, version, declarations):
    """Reconcile the parent profile's programs tokens with one CNMT snapshot."""
    if not 0 < application <= 0xffffffffffffffff or application & 0xfff:
        raise ValueError('invalid collection application ID')
    if not 0 <= version <= 0xffffffff or version not in inventory:
        raise ValueError('collection content version not present')
    expected = {application}
    for token in declarations:
        match = re.fullmatch(r'([1-9][0-9]{0,2})=([0-9A-Fa-f]{16})', token)
        if not match:
            raise ValueError('invalid collection program declaration')
        index, pid = int(match[1]), int(match[2], 16)
        if index > 255 or pid != application + index or pid in expected:
            raise ValueError('invalid or duplicate collection program index')
        expected.add(pid)
    rows = inventory[version]
    if len(expected) < 2 or set(rows) != expected:
        raise ValueError('collection profile roster does not match verified program inventory')
    programs = []
    for pid in sorted(expected):
        row = rows[pid]
        if (row.application != application or row.program != pid or row.version != version or
                row.source not in ('base', 'patched', 'base-only', 'update-only') or
                (version == 0) != (row.source == 'base')):
            raise ValueError('invalid collection program inventory identity')
        programs.append(Program(pid - application, pid, row.source))
    return Plan(application, version, tuple(programs))


def source_set_key(application, version, base_digest, update_digest, extractor_digest, *, merged=False):
    """Common base/update provenance, independent of the selected program."""
    if not 0 < application <= 0xffffffffffffffff or application & 0xfff:
        raise ValueError('invalid collection application ID')
    if not 0 <= version <= 0xffffffff:
        raise ValueError('invalid collection version')
    if (merged or version == 0) != (update_digest is None):
        raise ValueError('invalid collection source roles')
    def checked(digest):
        if not isinstance(digest, str) or not re.fullmatch(r'[0-9a-fA-F]{64}', digest):
            raise ValueError('invalid collection source digest')
        return digest.lower()
    fields = ['collection-source-v1', application, version, 'merged' if merged else 'separate',
              checked(base_digest), checked(update_digest) if update_digest is not None else None,
              checked(extractor_digest)]
    return hashlib.sha256(json.dumps(fields, separators=(',', ':')).encode('ascii')).hexdigest()


def manifest(plan, products, player_api_revision):
    """Require one completed player-ABI data manifest for every planned program.

    Paths are derived from validated IDs, not supplied by a guest or a pack.
    The caller must verify and stage actual files before publishing this JSON.
    """
    if type(player_api_revision) is not int or player_api_revision <= 0:
        raise ValueError('invalid player API revision')
    if set(products) != {p.program for p in plan.programs}:
        raise ValueError('collection products do not match planned roster')
    application = f'{plan.application:016X}'
    version = f'v{plan.version}'
    entries, keys = [], set()
    common_source = None
    for p in plan.programs:
        pid = f'{p.program:016X}'
        product = products[p.program]
        identity = product.get('program_identity') if isinstance(product, dict) else None
        if (not isinstance(identity, dict) or product.get('title_id') != pid or
                product.get('version') != version or product.get('romfs_at') or
                product.get('package') != f'org.nx2a.t{plan.application:016x}' or
                product.get('host') != 'host/libdmplay.so' or
                product.get('player_api_revision') != player_api_revision or
                identity.get('application_id') != application or identity.get('program_id') != pid or
                identity.get('source') != p.source):
            raise ValueError(f'{pid}: incompatible collection product identity or runtime')
        source = identity.get('source_set_key')
        if (not isinstance(source, str) or not re.fullmatch(r'[0-9a-f]{64}', source) or
                (common_source is not None and source != common_source)):
            raise ValueError(f'{pid}: missing or mismatched collection source set')
        common_source = source
        key, profile = identity.get('extraction_key'), product.get('profile_h')
        if any(not isinstance(d, str) or not re.fullmatch(r'[0-9a-f]{64}', d) for d in (key, profile)) or key in keys:
            raise ValueError(f'{pid}: missing or duplicate collection product fingerprint')
        keys.add(key)
        entries.append(dict(index=p.index, program_id=pid, source=p.source, root=p.root,
                            host=p.root + '/host/libdmplay.so', data_manifest=p.root + '/nx2a-data.json',
                            extraction_key=key, profile_h=profile))
    return dict(schema=1, application_id=application, version=version, entry_program=0,
                player_api_revision=player_api_revision, save_root='save', source_set_key=common_source, programs=entries)
