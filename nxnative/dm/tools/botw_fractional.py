"""Staged offline BOTW timing plans, based on Peanuts Native eb40bc6b.

Not registered in FRAME_STEP until the matching host clock is integrated.
The existing state page's scale at +0x10 remains independent. The auxiliary
4 KiB subpage at +0x1000 holds ratio (+0), DRS budget (+8), and the inverse
movie-playing flag (+0x10). Never patch sealed executable pages at runtime.
"""
from nso_asm import ADRP, B

V190 = 'cd57b23fa4bbad65803d9788c01821ee'
V160 = '8e9978d50bdd20b4c8395a106c27ffde'
AUX = 0x1000

# (main-relative instruction address, expected little-endian bytes, replacement)
# 1.9.0 is called after the existing CUTS; revert those seven changes first.
LEGACY = (
    (0x112670c, '4041201e', '6041201e'),
    (0x1126710, '7f070071', '7f0b0071'),
    (0x112665c, '58008052', '78008052'),
    (0x1126748, '1f090071', '1f0d0071'),
    (0x1126794, '3f090071', '3f0d0071'),
    (0x112691c, '03000014', 'c00000b4'),
    (0x1126974, '03000014', 'c00000b4'),
)
ROWS = {
    V190: LEGACY + (
        (0xe93dc8, '61f64239', '21008052'),
        (0x12670a4, '0859a852', 'p8'),
        (0x12670a8, '0308211e', '0308211e'),
        (0x12670ac, '0101271e', '010940bd'),
        (0x151d448, 'a8010034', 't151d454'),
        (0x151d46c, '6218221e', 'p9'),
        (0x151d470, '4108211e', '210140bd'),
        (0x1280ed8, '01102c1e', 'p7'),
        (0x1280ee4, '0008211e', 'e00040bd'),
        (0xd13910, '3edeff97', 'l'),
        (0xd140d0, '4edcff97', 'l'),
    ),
    V160: (
        (0xe557e8, '2905891a', '69008052'),
        (0x150ab50, '28880090', 'p8'),
        (0x150ab54, '018542bd', '010940bd'),
        (0x1c011d0, 'a1010034', 't1c011dc'),
        (0x1c011e8, '6218221e', 'p9'),
        (0x1c011f4, '4108211e', '210140bd'),
        (0x18522fc, '01102c1e', 'p10'),
        (0x1852300, '0008211e', '400140bd'),
        (0x1821574, '0001231e', 'p10'),
        (0x1821588, '00082b1e', '400140bd'),
        (0x1618480, '090140bd', '09102e1e'),
        (0xfaf62c, '1de34594', 'l'),
        (0xfafe5c, '11e14594', 'l'),
    ),
}
MOVIE = {V190: (1, 0xd0b208), V160: (0, 0x21282a0)}


def prepare(build, code, state, legacy_cuts_applied):
    """Resolve all replacements without writing anything; reject wrong layouts."""
    if build not in ROWS or legacy_cuts_applied != (build == V190):
        raise ValueError('BOTW timing plan does not match the rewrite method')
    if state <= max(off for off, _, _ in ROWS[build]) or state & 0xfff or code & 3 or code < state + 0x4000:
        raise ValueError('BOTW timing plan requires an independent state and code page')
    aux = state + AUX
    reg, tail = MOVIE[build]
    # The donor 1.6.0 uses STRB w0,[x7] despite declaring its flag at +0x10.
    # ADRP rounds to a page, so use the explicit +0x10 displacement for both.
    helper = (ADRP(7, code, aux), 0x390040e0 | reg, B(code+8, tail))
    rows = []
    for off, old, spec in ROWS[build]:
        if spec.startswith('p'):
            word = ADRP(int(spec[1:]), off, aux)
        elif spec.startswith('t'):
            word = B(off, int(spec[1:], 16))
        elif spec == 'l':
            word = B(off, code) | 0x80000000
        else:
            word = int.from_bytes(bytes.fromhex(spec), 'little')
        rows.append((off, old, word))
    return tuple(rows), helper


def apply(ctx, build, legacy_cuts_applied):
    """Validate every expected instruction before emitting any patch words."""
    rows, helper = prepare(build, ctx.here(), ctx.state, legacy_cuts_applied)
    for off, expected, _ in rows:
        ctx.site(off, expected)
    for word in helper:
        ctx.emit(word)
    for off, _, word in rows:
        ctx.put(off, [word], 'BOTW verified fractional clock plan')
