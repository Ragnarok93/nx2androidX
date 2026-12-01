# The Legend of Zelda: Breath of the Wild (01007EF00011E000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
import os, struct
from nso_asm import ADRP, B, LDRX

# Exact-build fractional timing plans from Peanuts Native eb40bc6b. Keep
# these in this profile so the existing rewrite key and per-title source
# receipt cover every executable change. 1.6.0 uses its own Android plan.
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

CUTS = {
  # The Legend of Zelda: Breath of the Wild 1.9.0 (v1114112) main: 60 fps. The main loop of sead::GameFrameworkNx (main+0x112660c) runs a dynamic interval (framework +0x267 = 1):
  # every frame it computes how many vsyncs the last frame needed (rounded up), clamped to [2, max 3] (the max comes from the interval controller +0xc, constructed at main+0x1126c04); it steps up after 3 overrunning frames in a row,
  # steps down one level every 6 frames until 2, and hands the result through setWaitVsyncInterval (vtable +0x130, main+0x11269b8) to presentation (nvnWindowSetPresentInterval).
  # The game logic time step follows it: ksys::VFR is initialized with a base interval of 2 (constant 2 at main+0x127e740 → VFR::init main+0x151d2d0), and every frame VFR::updateInterval (main+0x151d3d0,
  # called at main+0xcf9ad4 / main+0x1281044) takes the framework's current interval (vtable +0x138); the frame ratio = current interval / 2 -- at interval 1 each frame advances half a 30 fps tick and the game speed stays the same;
  # when it struggles and steps back to 2 / 3 the ratio is 1 / 1.5, again at the same speed. So only the floor changes from 2 to 1: the lower bound of the candidate interval (two places), the step-down target recorded when stepping up, max(candidate, 3) - 1 → max(candidate, 2) - 1,
  # and stepping down stops at < 3 → < 2. On hardware the same logic starting from 1 would also be 60 fps; it falls back to 30 by itself only when its input shows a slow frame (the last two cuts make that input include the GPU time).
  # With the frame step (FRAME_STEP below) the host's step replaces the controller's interval, except while the game's own VFR override is set (and at fps_target 0): the framework then keeps the controller's
  'cd57b23fa4bbad65803d9788c01821ee': [
    (0x112670c, '6041201e', '4041201e', 'lower bound of the candidate interval: fmov s0,s11 (2.0) → fmov s0,s10 (1.0)'),
    (0x1126710, '7f0b0071', '7f070071', 'lower bound of the candidate interval: cmp w27,#2 → cmp w27,#1'),
    (0x112665c, '78008052', '58008052', 'step-down target recorded when stepping up, max(candidate, w24) − 1: mov w24,#3 → mov w24,#2'),
    (0x1126748, '1f0d0071', '1f090071', 'step-down target recorded when stepping up: cmp w8,#3 → cmp w8,#2'),
    (0x1126794, '3f0d0071', '3f090071', 'stepping down stops at < 3 → at < 2: cmp w9,#3 → cmp w9,#2'),
    # The controller's input (framework +0x250, controller main+0x1126cec..) is the main thread's CPU span up to the draw step (about 2.7 ms in the first shrine), so GPU-bound frames stayed at interval 1 and the game ran slow
    # (iPhone 16 Pro Max: 25 ms frames, two thirds of the speed). The game has a GPU-time path that uses max(CPU span, GPU time between the frame's two timestamp reports, framework +0x220, read after the fence wait)
    # but takes it only while [main+0x1e3a638]+0x1d2b8 is set (64 of 6,046 shrine frames); both of its checks become branches into it. The GPU time needs the profile's gpu_timestamps segment
    (0x112691c, 'c00000b4', '03000014', 'interval controller always takes the GPU time path (CPU span timing): cbz x0,#0x1126934 → b #0x1126928'),
    (0x1126974, 'c00000b4', '03000014', 'interval controller always takes the GPU time path (takes max(CPU span, GPU time)): cbz x0,#0x112698c → b #0x1126980'),
  ],
}

# Breath of the Wild: the framework's interval controller (the 60 fps cuts above) hands its interval to setWaitVsyncInterval (main+0x11269b8), which the main loop calls once a frame
# (main+0x11267c0); the framework keeps it at fw+0x244 (getter vtable +0x138, read by both callers of VFR::updateInterval and directly in 43 places) and passes it on to
# nvnWindowSetPresentInterval. The stub at the setter's entry replaces it with the host's step, read once a frame: ksys::VFR::updateInterval (main+0x151d3d0, x0 = the VFR at
# [main+0x1e93890]; called from GameScene::calc and the per-frame delegate main+0x1280f80) takes the framework's interval in the next frame (ratio = step / 2, base interval 2, and the
# int interval that 16 pieces of logic read), so the time step and everything else that reads the interval agree. The step is not written into the VFR call itself: the game presents
# on its own thread, so the host's step can change between the two VFR calls of a frame. The VFR's own override (+0x29 flag, +0x2c interval: 2 at main+0xc3b588 and main+0xc5ebf8,
# 1 at main+0xc609d8, set and cleared by game scenes) wins in the VFR:
# a stub there publishes it at state +0x24 so the host holds frames that long, and the setter stub leaves the framework's interval to the game while it is set. x16 / x17 are free
# at both entries
def legacy_frame_step(ctx):
    here, emit, fs_site, fs_put, FS_STATE_OFF = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state
    fs_site(0x11269b8, 'fd7bbea9'); fs_site(0x151d3d0, 'fd7bbea9')
    start = here(); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xb9400211,   # ldr w17,[x16]          target fps (0 = off)
              0x34000191):  # cbz w17,orig (+12)
        emit(w)
    emit(ADRP(17, here(), 0x1e93890)); emit(LDRX(17, 17, 0x890 // 8))   # the VFR
    for w in (0xb4000131,   # cbz x17,orig (+9)
              0x3940a631,   # ldrb w17,[x17,#0x29]   the VFR's override
              0x350000f1,   # cbnz w17,orig (+7)     the framework keeps the game's interval
              0xb9402211,   # ldr w17,[x16,#0x20]    step in vsyncs
              0x340000b1,   # cbz w17,orig (+5)      not decided yet
              0x2a1103e1,   # mov w1,w17
              0xf9401a11,   # ldr x17,[x16,#0x30]
              0x8b214231,   # add x17,x17,w1,uxtw
              0xf9001a11,   # str x17,[x16,#0x30]    vsyncs stepped
              0xa9be7bfd):  # orig: stp x29,x30,[sp,#-0x20]!
        emit(w)
    emit(B(here(), 0x11269bc))
    fs_put(0x11269b8, [B(0x11269b8, start)], 'setWaitVsyncInterval: the host\'s step unless the VFR override is set (state page target fps; 0 = the game\'s interval)')
    start = here(); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xb9400211,   # ldr w17,[x16]          target fps (0 = off)
              0x340000b1,   # cbz w17,orig (+5)
              0x3940a411,   # ldrb w17,[x0,#0x29]    the VFR's override
              0x34000051,   # cbz w17,pub (+2)       none: 0
              0xb9402c11,   # ldr w17,[x0,#0x2c]
              0xb9002611,   # pub: str w17,[x16,#0x24]  the game's own step: the host holds frames that long
              0xa9be7bfd):  # orig: stp x29,x30,[sp,#-0x20]!
        emit(w)
    emit(B(here(), 0x151d3d4))
    fs_put(0x151d3d0, [B(0x151d3d0, start)], 'VFR::updateInterval: its own override published for the host (state page target fps; 0 = original)')
def common_frame_step(ctx):
    here, emit, fs_site, fs_put, FS_STATE_OFF = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state
    # Held buttons: sead::ControllerBase::updateDerivativeParams_ counts frames
    # instead of game time. Use the VFR ratio, retaining the original constant
    # while VFR is absent or its ratio is nonpositive. Donor Peanuts Native.
    fs_site(0xeb0f80, '08f144f9'); fs_site(0xeb0f88, '080140bd')
    start = here(); emit(0xbd400108)   # ldr s8,[x8] (original 1.0)
    emit(ADRP(8, here(), 0x1e93890)); emit(LDRX(8, 8, 0x890 // 8))
    for w in (0xb40000a8, 0xbd403d00, 0x1e202008, 0x5400004d, 0x1e204008):
        emit(w)
    emit(B(here(), 0xeb0f8c))
    fs_put(0xeb0f88, [B(0xeb0f88, start)], 'held-button counts step by VFR ratio')
    # Render scale (state +0x10, float written by the loader: DM_RENDER_SCALE, 1.0 by default; independent of the frame step). The dynamic-resolution method (main+0x12666e4) keeps a
    # scale in 0.8–1.0 rounded to 0.05 steps (+0x1218, main+0x1266818), or the game's forced 0.75 / 0.5 (+0x284 & 0x1800), in s8; from main+0x1266880 it applies s8: each view's
    # scale (+0x28a0 / +0x28a4 = s8 × base width (+0x1214: 1600 docked, 1280 handheld) / output width), from which the scene buffers are sized each frame (main+0x106340c), the
    # shader ratio uking_dynamic_resolution_ratio and the other readers (main+0xc3c3f4, an LOD check at main+0x14126b4). Setting s8 there keeps them all consistent (a multiply in the
    # size function, TOTK's way, would leave the ratio and those readers at the old scale). The apply block runs only when the dynamic path has just recomputed the scale (+0x280 bit 4,
    # set at main+0x1266830) or in a forced mode, else main+0x126686c skips it; with a factor it is taken every frame, as in the dynamic mode, so the factor holds with dynamic
    # resolution off too. Factors above 1.0 are refused by the loader: the per-frame texture pool's size is unknown. x8, s0, s1 and the flags are dead at both sites
    fs_site(0x1266880, '88ae40f9'); fs_site(0x126686c, struct.pack('<I', B(0x126686c, 0x1266950)).hex())
    apply = here(); emit(ADRP(8, here(), FS_STATE_OFF))
    for w in (0xbd401100,   # ldr s0,[x8,#0x10]      render scale
              0x1e202008,   # fcmp s0,#0.0
              0x540000ad,   # b.le orig (+5)         not set
              0x1e2e1001,   # fmov s1,#1.0
              0x1e212000,   # fcmp s0,s1
              0x54000040,   # b.eq orig (+2)         1.0: the game's own scale
              0x1e204008,   # fmov s8,s0             the host's scale
              0xf940ae88):  # orig: ldr x8,[x20,#0x158]
        emit(w)
    emit(B(here(), 0x1266884))
    fs_put(0x1266880, [B(0x1266880, apply)], '3D view scale = the host render scale (1.0 = the game\'s dynamic resolution)'); ctx.render_scale = 1
    start = here(); emit(ADRP(8, here(), FS_STATE_OFF))
    for w in (0xb9401108,   # ldr w8,[x8,#0x10]      render scale (float bits)
              0x34000088,   # cbz w8,skip (+4)       not set
              0x52091908,   # eor w8,w8,#0x3f800000
              0x34000048):  # cbz w8,skip (+2)       1.0
        emit(w)
    emit(B(here(), 0x1266880)); emit(B(here(), 0x1266950))   # apply the host's scale; skip: the original branch
    fs_put(0x126686c, [B(0x126686c, start)], 'scale apply block taken every frame when the host render scale is not 1.0')

# Android uses the audited fractional timing contract. Keep Apple and the
# independent menu-repeat/render-scale stubs on their established paths.
def frame_step(ctx):
    if os.environ.get('DM_TARGET', 'apple') == 'android':
        apply(ctx, V190, True)
    else:
        legacy_frame_step(ctx)
    common_frame_step(ctx)

FRAME_STEP = {V190: frame_step}
if os.environ.get('DM_TARGET', 'apple') == 'android':
    def frame_step_160(ctx):
        apply(ctx, V160, False)
    FRAME_STEP[V160] = frame_step_160
