"""Explicit, source-audited legacy guest/runtime compatibility transitions."""
FFR_TITLE = '0100606026F12000'

# c8d2423 -> bfafb1c: assembler adds helpers; FFR retains its registered
# allocator and region paths, and the loader retains legacy gate/key metadata.
# New auto-detected CVar/fixed-rate metadata is optional, not retroactively applied.
FFR_OLD = {
    'patch_nso.py': 'a931bbec00ce9bd14481a88dcead9be32b7488817136a37df20376dae0d8c4b0',
    'nso_asm.py': '2a6d0e35e5d39ea92f93cba199aaeec0022625ca080a9caa4feda405c562db10',
    'nso_code.py': '0b9d0317438b2cf729030ccc5fa37fbc8abb9fad72d1d8babe448faebdc1d0bb',
}
# 7b62ca9 -> 5939813 -> ecf0d5a -> 0107c82 changed x18 slot copies,
# folded thread-slot offsets and spin-loop emission. The loader still fills
# the old key page and checks ANDROID_TSD only when the image declares it.
# A host update keeps the installed code and does not retrofit these rewrites.
FFR_PATCH_ONLY = frozenset({
    '6c3d18497cc1a31fc3ed560162e973b326daa640eb2bb013e9adfe30d8e5e82d',
    '4d8e49d8ba2f6275b341413ae1823c422f2a743b4f331fec74625bf0ed7408a5',
    'bc5fe47c5d163ded449aeeb30d38f818a58dcc1d7ee2c07e07553c1591924a3c',
})
FFR_CURRENT = {
    'patch_nso.py': '33af1ba3b3eb07d28a5275ead23ab86c9e2f0270fdfe08a60c650cd5307fe97b',
    'nso_asm.py': 'b74c0d35748f8c3b0aff09f8950eb112105a198e7a4d0c99e620622f8cac5e7f',
    'nso_code.py': FFR_OLD['nso_code.py'],
}
FFR_MODULES = frozenset({'84e182f72ee1da4f477804bd05b54c15',
                        'ab62fe8edd07a6a293f885d54359e559',
                        '0023a1b06130cd795f7bc4613772af0a'})


def compatible_ffr_legacy(title_id, record, stale, modules, current):
    """Match a complete audited source tuple and its exact set of differences."""
    if title_id.upper() != FFR_TITLE or current != FFR_CURRENT:
        return False
    ids = [m.get('build_id') for m in modules or ()]
    if len(ids) != len(FFR_MODULES) or set(ids) != FFR_MODULES:
        return False
    seen = {}
    for line in record.splitlines():
        digest, _, path = line.strip().partition('  ')
        if path in FFR_CURRENT:
            if path in seen:
                return False
            seen[path] = digest
    if seen.keys() != current.keys():
        return False
    changed = {name for name in current if seen[name] != current[name]}
    if set(stale) != changed:
        return False
    return seen == FFR_OLD or (changed == {'patch_nso.py'} and seen['patch_nso.py'] in FFR_PATCH_ONLY)
