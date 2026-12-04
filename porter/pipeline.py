# The port: a game folder (NSP / XCI, or NSZ / XCZ: porter.dumps) + prod.keys + the game's profile → <App>.apk and <App>-data/ (docs/ARCHITECTURE.md "The port").
# The steps every platform shares are upstream's (porter.upstream.nsp: scan, extraction, the shader split, stage reuse, progress); the Android ones are here:
# the rewrite for DM_TARGET=android, the Vulkan shader bundle, the host built with the player's NDK, the APK, the data pack and the install.
# Work files go where upstream's NSP script puts them, <game folder>/<title ID>_build/ (extract/, aoc/, shader/, logs/ are shared with an iOS build of the same folder),
# with the Android ones in its android/ folder.
import errno, hashlib, importlib.util, json, mmap, os, re, shutil, socket, struct, subprocess, sys, traceback, tempfile
from dataclasses import dataclass
from pathlib import Path

from porter.file_hash import CHUNK_BYTES, file_hexdigest

from porter import collection, collection_payload, config, datapack, direct_romfs, dumps, fpslocker, glslc_inputs, install, paths, product_cache, profiles, programs, resources, romfs_pack, signing, toolchain
from porter.revision import PLAYER_API_REVISION
from porter.adb import NO_ADB, Adb, AdbError
from porter.paths import DM, NXNATIVE
from porter.upstream import BuildError, PROG, android_profile, game, nacp, nsp, profile_guess, say, trinity, uepak

PY = sys.executable
# The overlay's font (Port.ui_font)
UI_FONT = DM / 'third_party/fusion-pixel-font/fusion-pixel-12px-proportional-zh_tw.nxpf'
# The shared font the tools ship: the game's Chinese and Korean text (the console's own shared fonts 1-4; dm/tools/cjk_font.py builds it)
SHARED_CJK = DM / 'tools/shared_cjk.ttf'


def ui_font_assets():   # {name under assets/: file}: the overlay's font and its license files (Port.ui_font; porter host puts them in an APK ported before them)
    d = UI_FONT.parent
    return {'font/ui.bin': UI_FONT, **{f'font/{f.relative_to(d).as_posix()}': f for f in sorted(p for p in d.rglob('*.txt'))}}
def runtime_shader_license_assets():
    return {
        'licenses/sgsr1.txt': DM / 'android/shaders/licenses/sgsr1.txt',
        'licenses/sgsr2.txt': DM / 'third_party/sgsr2/LICENSE',
    }


# The letters of the button-icon font (make_ext_font.py knocks them out of the icons): a bold system font of the machine that ports, never shipped in the repository
LETTER_FONTS = [f'{os.environ.get("WINDIR", "C:/Windows")}/Fonts/{f}' for f in ('ARLRDBD.TTF', 'arialbd.ttf')] + [
    '/System/Library/Fonts/Supplemental/Arial Rounded Bold.ttf', '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf', '/usr/share/fonts/TTF/DejaVuSans-Bold.ttf',
    # Android's own bold fonts (a phone has no Arial): the letters are knocked out of a solid plate, so any bold font does
    '/system/fonts/Roboto-Bold.ttf', '/system/fonts/DroidSans-Bold.ttf', '/system/fonts/SourceSansPro-Bold.ttf',
    '/usr/share/fonts/liberation/LiberationSans-Bold.ttf', '/usr/share/fonts/noto/NotoSans-Bold.ttf']   # after DejaVu: a machine that has both keeps the font (and its cache key) it had


def public_split_export_dir(path):
    """Keep standalone APK/companion files outside another app's protected Android/data tree.

    On Android 11+, MANAGE_EXTERNAL_STORAGE does NOT grant a standalone game
    access to the builder's Android/data/com.nx.android directory. Export onto
    the same storage volume's public Download directory instead. A standalone
    game always requires its companion files, and both artifacts remain together.
    """
    path = Path(path)
    parts = path.parts
    for i in range(len(parts) - 2):
        if parts[i].lower() == 'android' and parts[i + 1].lower() in ('data', 'obb'):
            return Path(*parts[:i]) / 'Download' / 'nx2android-ports'
    if str(path).startswith(('/data/user/0/com.nx.android/', '/data/data/com.nx.android/')):
        return Path('/sdcard/Download/nx2android-ports')
    return path


@dataclass(frozen=True)
class GameUpdate:
    patch: Path | None
    title: str
    old_version: str
    version_floor: int
    key: Path
    previous_companion: tuple[str, str] | None = None
    dlc: tuple[Path, ...] = ()
    old_dlc: tuple[int, ...] = ()
    old_apk: Path | None = None
    old_data: Path | None = None


@dataclass
class Options:
    folder: Path                       # the game's folder: the base game, its updates and DLC
    keys: Path = None                  # prod.keys
    out: Path = None                   # where the APK and the data pack go (default: the game folder)
    version: str = ''                  # v<N> to pack (default: the newest in the folder)
    language: str = ''                 # a code or a name (default: English)
    language_preferred: str = ''       # the language the device is set to: the pack follows it when the game has it (a wish, not a demand)
    app_name: str = ''                 # the launcher label (default: the game's name in its control data)
    app: bool = False                  # the nx2android app's mode: no APK and no install — the pack carries the host (libdmplay.so), the drivers and the icon; the app runs the game itself
    self_contained: bool = False       # build a per-game APK with its data pack embedded; first launch extracts it privately
    game_update: GameUpdate = None     # exact, signed upgrade target for a standalone export
    install: bool = False              # install on the device after packing
    device: str = ''                   # adb serial
    replace_signer: bool = False       # uninstall an app of the same package signed with another key
    debug: bool = False                # a development build: debug information, debuggable, DM_CTL
    experimental: bool = False         # a game not ported to Android yet: a provisional profile from upstream's survey (or a copy of its iOS profile), status experimental
    package: str = ''                  # the app's package instead of the profile's (a test install beside another build of the game)
    allow_damaged_media: bool = False  # explicit opt-in; executable/other data remain strict
    fps60: bool = False                # 60 fps: the profile's own frame-rate cap, else the build's FPSLocker-Warehouse config (porter/fpslocker.py)
    vulkan_driver: Path = None         # an arm64 Vulkan driver (Mesa's Turnip) packed in the APK and used instead of the system's (DM_VK_DRIVER, dm/android/gfx_vk_core.c)
    vulkan_driver_dir: Path = None     # a folder of arm64 Vulkan drivers: the APK carries them all and the game's launcher lets the player pick one (drivers.txt)
    shared_font: Path = None           # a TrueType font packed as the system's shared fonts, instead of the device's Roboto (DM_SHARED_FONT, dm/host/hle_sdk16.c)
    firmware: Path = None              # the player's system content files (.nca), for the profile's sysdata titles (extract_sysdata; DM_SYSDATA, dm/host/hle_fs.c)
    mt_replay: bool = False            # multithread replay: DM_VK_MT_REPLAY=1 in env.txt (dm/android/gfx_vk_dq.c), after the profile's env rows
    touch: bool = False                # a game played by touch: the on-screen gamepad starts hidden (TOUCH_SETTINGS), so it takes none of the game's touches
    native_keyboard: bool = False      # optional Unicode Android IME (requires SDK/JDK)
    external_display: bool = False     # compile the optional external-screen activity with the Android SDK
    vercode_offset: int = 0            # added to the APK's versionCode: a rebuild of the same game version installs over a build with a higher one (version_code)
    alias_headroom: int = None         # GB more alias region (alias_headroom); None: ALIAS_HEADROOM for a version the profile was not brought up on, none for one it was
    romfs_at: str = None               # with install: the folder on the device the app reads the RomFS from (porter/install.py), 'app' for its files folder; None: as the device has it
    romfs_push: bool = False           # with romfs_at: push the pack's RomFS into that folder first
    jobs: int | None = None
    no_lsfg: bool = False              # build the host without the frame generation (the lsfg/ code, dm/android/build.py --no-lsfg): the host is then smaller and the frame generation reports "not in this build"
    program: str = ''                 # opt-in exact program selection
    collection_product: bool = False   # internal relocatable player-ABI pack; not an installable APK


# The Vulkan driver loader and its four hooks: the host loads a driver through libadrenotools (dm/android/gfx_vk_core.c,
# DM_VK_DRIVER). The loader is the app's own: the host dlopens it by name, and the Android linker looks a bare name up in
# LD_LIBRARY_PATH, in the caller's DT_RUNPATH and in the namespace's default library paths — the app's native library
# folder is the only one of those the app controls (the app's private host folder, where the host itself lives, is none
# of them, so a loader copied there is never found). The hooks travel with the host: it hands the loader the folder it
# sits in, and the loader looks the hooks up there.
# The phone has no C++ compiler, so the loader is built for it here (packaging/android-apk/build_adrenotools.py) and
# shipped in the app's assets; on a computer the host builds it (dm/android/build.py --adrenotools).
ADRENOTOOLS_LOADER = 'libadrenotools.so'
ADRENOTOOLS_HOOKS = ('libhook_impl.so', 'libmain_hook.so', 'libfile_redirect_hook.so', 'libgsl_alloc_hook.so')
ADRENOTOOLS_LIBS = (ADRENOTOOLS_LOADER,) + ADRENOTOOLS_HOOKS


def prebuilt_loader():
    """The driver loader built for the phone (the tool tree's tools/adrenotools), when it is there"""
    d = DM.parent.parent / 'tools' / 'adrenotools'
    return sorted(d.glob('*.so')) if d.is_dir() else []


def launcher_dex():
    """The launcher's dex (the APK's launcher activity, the page the player picks the language and the driver on): built on the computer
    (packaging/android-apk/build_launcher.py) and shipped in the tool tree; None when it was not built (the APK's game is then the entry)"""
    for p in (DM.parent.parent / 'tools' / 'launcher.dex',                                    # the tool tree (the phone, the bundle)
              NXNATIVE.parent / 'packaging/android-apk/.cache/launcher.dex',                 # a developer's checkout
              NXNATIVE.parent / 'packaging/android-apk/.cache/assets/tool/tools/launcher.dex'):  # the built assets
        if p.is_file(): return p
    return None


def driver_lib_name(path):
    """The name --vulkan-driver's library gets in the APK: the package manager extracts only lib*.so from lib/<abi>/, so a driver named otherwise (Mr Purple's
    Turnip T30 is vulkan.purple.so, other Turnip builds vulkan.freedreno.so) never reached the app's library folder, and adrenotools fell back to the system's driver"""
    name = Path(path).name
    return name if name.startswith('lib') else f'lib{name}'


def app_stem(g, name):   # the file name of the APK and the data pack: the profile's iOS IPA name without .ipa (NeoTheWorldEndsWithYou)
    ipa = g.get('ipa') or nsp.ipa_name(name, g.title_id)
    return ipa[:-4] if ipa.endswith('.ipa') else ipa


# --touch: the pause menu's first-launch defaults for a game played by touch. The gamepad's controls take every touch that goes down on them or near them (front_player.c ctl_at,
# overlay_layout.h ov_reach: about a quarter of a tablet's screen, at its sides); hidden, only the menu button does and every other touch is the game's, in both modes (hle_hid.c
# touch_on). As Unpacking's profile (setting overlay=0); the pause menu's Gamepad item shows it again, and a controller works either way
TOUCH_SETTINGS = {'overlay': '0'}

MIIMODEL_TITLE = 0x0100000000000802
FONT_TITLES = (0x0100000000000811, 0x0100000000000810)   # FontStandard, FontNintendoExtension: the host's shared fonts (hle_sdk16.c font_sysdata)
def sysdata_no_firmware(name, ids):   # the one [RED] line for a profile whose system data is not given (--firmware): what the host draws in its place
    text = f'{name} reads system data from the console\'s firmware ({", ".join(f"{t:016x}" for t in ids)}); without --firmware <your firmware dump\'s system content folder> the host\'s stand-in is used'
    if MIIMODEL_TITLE in ids: text += ' and those parts draw nothing (MiiModel: the Mii heads)'
    fonts = [t for t in ids if t in FONT_TITLES]
    if fonts: text += (f'; without the console\'s shared fonts ({", ".join(f"{t:016x}" for t in fonts)}) the host draws with its stand-ins (Android\'s own font and the generated button icons), '
                       'and a game that needs a glyph they lack can fail at start: --shared-font <ttf> is the other way (the standard font)')
    return text

VERCODE_OFFSET_MAX = 65535   # Switch versions are 65536 apart (v65536, v131072): a rebuild of one, offset by this much at most, stays below the next one's port


def version_code(ver, offset=0):
    """The APK's versionCode: the Switch version number (v196608 → 196609), so an update of the game installs over the base game's port. Android installs an APK over one
    with the same versionCode, never over a higher one (INSTALL_FAILED_VERSION_DOWNGRADE): offset (porter port --vercode-offset) lifts a rebuild above a build already on
    the device (an earlier rebuild with an offset, a port of a later version) and keeps its saves, where an uninstall deletes them"""
    if not 0 <= offset <= VERCODE_OFFSET_MAX: raise BuildError(f'the versionCode offset must be 0 to {VERCODE_OFFSET_MAX} (the next game version\'s port must stay above it): {offset}')
    return nsp.vnum(ver) + 1 + offset


ALIAS_HEADROOM, ALIAS_HEADROOM_MAX = 8 << 30, 48   # the automatic headroom (bytes); the most --alias-headroom takes (GB: a 64 GB block with Engage's 5 GB layout)
def alias_headroom_gb(gb):   # --alias-headroom checked: None (automatic) or 0 .. ALIAS_HEADROOM_MAX GB
    if gb is not None and not 0 <= gb <= ALIAS_HEADROOM_MAX: raise BuildError(f'--alias-headroom {gb}: give 0 to {ALIAS_HEADROOM_MAX} GB')
    return gb
ALIAS_HINT = ('if it still crashes after "[RED] [mem] AllocateAddressRegion … refused" (0x1803), port again with a larger --alias-headroom '
              '(the Port tab\'s Extra address space)')


def alias_headroom(tsv, gb=None):
    """A profile's guest block for a game whose profile declares virtual address memory (a sys_resource row, not 0): mem_alias and mem_reserve grow by gb GB (None: ALIAS_HEADROOM,
    which a derived profile gets; the player's --alias-headroom, for any port), so the heap (the rest of the block, hle_svc.c mem_init) stays as it is. Such a game takes its
    memory as address regions in the alias region, and how it does depends on its build: the profile's alias region was sized for the tested build. Donkey Kong Country Returns HD on the Y700 (GitHub issue #26): update 1.1.0 reserves about 1.8 GB of regions, up to
    +2.75 GB of the 4.375 GB alias region; its base game v0 (main 8ac516e8…) first hands pool − used to a StandardAllocator as one 3.14 GB region, which 1.1.0 does not, and then
    reserves Unity's regions above it. In the 4.375 GB region it was refused (0x1803) a few seconds in and crashed at main+0x829630; with 1 GB more it crashed in the opening movie at
    +5.37 GB. Unity frees regions and makes new ones higher up, so the highest address keeps rising above the bytes reserved (4.8 GB): +6.26 GB after the movie, +7.01 GB in 1-1,
    and below +7.25 GB from there to 22 minutes of play with 8 GB more, at 60 fps. A profile without the row (the host then reports 32 MB) is older than the key, and its games set
    a heap; it is left as it is. The Android host reserves the block with MAP_NORESERVE, so the address space costs no memory (Xenoblade Chronicles 3 runs in a 64 GB alias region).
    → (old alias, new alias), or None when the profile is left as it is (gb 0 too)"""
    add = ALIAS_HEADROOM if gb is None else gb << 30
    lines = tsv.read_text(encoding='utf-8').splitlines()
    rows = {l.split('\t', 1)[0]: i for i, l in enumerate(lines) if '\t' in l and not l.startswith('#')}
    val = lambda k, d=None: int(lines[rows[k]].split('\t')[1], 0) if k in rows else d
    if not add or not val('sys_resource', 0) or 'mem_alias' not in rows or 'mem_reserve' not in rows: return None
    alias, reserve = val('mem_alias'), val('mem_reserve')
    lines[rows['mem_alias']], lines[rows['mem_reserve']] = f'mem_alias\t{alias + add:#x}', f'mem_reserve\t{reserve + add:#x}'
    lines.insert(min(rows['mem_alias'], rows['mem_reserve']), f'# porter: {add >> 30} GB more alias region than the tested build\'s ({alias:#x}), and the block with it, for this build\'s address regions')
    tsv.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    return alias, alias + add


def pick_language(asked, preferred, have):
    """The language to pack: the one that was asked for (--language / the settings: a demand, the build stops when the game lacks it), else the phone's own language when the game has
    it (a wish: the port never fails for it), else the game's first language. have: the game's languages (empty: unknown).
    → (code, notes): the notes say what became of a wish that went nowhere, so the player sees why the phone's language did not follow"""
    notes = []
    if asked:
        want = nsp.language_code(asked)
        if not want: raise BuildError(f'unknown game language {asked!r}')
        return nsp.game_language(want, True, have), notes
    want = nsp.language_code(preferred) if preferred else None
    if not want:
        lang = nsp.game_language('en-US', False, have)
        if preferred: notes.append(f"the phone's language {preferred!r} is not a language code the porter knows: the pack keeps {lang}")
        return lang, notes
    lang = nsp.game_language(want, False, have)
    if have and want not in have and nsp.LANG_NEAR.get(want) not in have:
        notes.append(f'the game has no {want} ({dict(nacp.LANGUAGES)[want]}): the pack keeps {lang}')
    return lang, notes


def registered_patches():
    """{build ID: (the file, [the reason of each patch])} of the files the rewriter loads (patch_nso.py "Registered patches": dm/tools/sdk_patches.py and the profiles' patches.py;
    CUTS and OBS by their reasons, FRAME_STEP as its stubs)"""
    out = {}
    for n, p in enumerate([DM / 'tools/sdk_patches.py'] + sorted((DM / 'games').glob('*/patches.py'))):
        spec = importlib.util.spec_from_file_location(f'porter_patches_{n}', p); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
        rel = p.relative_to(DM.parent).as_posix()
        for kind in ('CUTS', 'OBS', 'FRAME_STEP'):
            for bid, v in getattr(m, kind, {}).items(): out.setdefault(bid, (rel, []))[1].extend(['frame step stubs'] if kind == 'FRAME_STEP' else [x[3] for x in v])
    return out


def lost_patches(builds, exefs, mods, table=None):
    """The modules of a derived port whose build has no registered patch while the profile's tested builds of it have some: the rewriter applies a module's patches by its build ID
    only, so the module runs without them. Unpacking's base game v0 ships sdk 2d369d99… (no cuts until GitHub issue #26) where update 2.01's sdk 357efc19… has the node-area and
    1 GB alignment cuts, without which Unity's camera target got no address region and the title was white. → ['<module> build … is not the tested …: …'], one per module"""
    table = registered_patches() if table is None else table
    out = []
    for m in mods:
        if not (exefs / m).is_file(): continue
        bid, tested = nsp.build_id(exefs / m), sorted({b[m] for b in builds.values() if b.get(m)})
        lost = [(t, *table[t]) for t in tested if t in table]
        if bid in tested or bid in table or not lost: continue
        why = '; '.join(f'{f}: ' + ', '.join(dict.fromkeys(r.split(':')[0] for r in rs)) for _, f, rs in lost)
        out.append(f'{m} build {bid[:8]}… is not the tested {", ".join(t[:8] + "…" for t in tested)} and has none of its {sum(len(rs) for _, _, rs in lost)} registered patches ({why})')
    return out


def inspect(folder, keys=None):
    """What a game folder holds, without extracting anything: the GUI's game card and `porter inspect`. keys: prod.keys (default: the configured one), which reads the title ID
    of a dump with neither a ticket nor a [title ID] tag (an untagged cartridge dump) from its NCA headers"""
    p = Path(folder).expanduser()
    base = p if p.is_file() else None
    if base is not None: p = p.parent
    app, fam = nsp.scan_nsps(p, dumps.EXTS, keys or config.load().get('keys'), base)
    g, ap = profiles.by_title(app)
    files = [fam['base'], *(p for _, p in fam['updates']), *(p for _, _, p in fam['dlc'])]

    def where(f):   # the subfolder it was found in ('' when it sits next to the picked file): the GUI's card and the app say where each file came from
        return f.parent.name if f.parent != p else ''

    info = dict(title_id=f'{app:016X}', base=fam['base'].name, updates=[{'version': f'v{v}' if v is not None else None, 'file': f.name, 'folder': where(f)} for v, f in fam['updates']],
                dlc=[{'title_id': f'{t:016X}', 'version': f'v{v}' if v is not None else None, 'file': f.name, 'folder': where(f)} for t, v, f in fam['dlc']], profile=None, android=None, versions=[], pack=None, supported=False, reason='',
                compressed=[p.name for p in files if dumps.compressed(p)])   # NSZ / XCZ: decompressed during the port into the build folder's tmp/, deleted once extracted
    info['experimental'] = not (g and ap)   # a port can still be tried: porter port --experimental
    if not g:
        info['reason'] = f'no game profile for {app:016X}: this game is not supported yet (an experimental port surveys it and guesses a profile; it may not start)'
        return info
    builds = g.builds()
    have = nsp.nsp_versions(fam, builds)
    pack = max(have, key=nsp.vnum)
    info.update(profile=g.id, name=g.get('name', g.id), versions=sorted(have, key=nsp.vnum), pack=pack,
                registered={v: b.get('display', '') for v, b in builds.items()}, derived=pack not in builds)
    if not ap:
        info['reason'] = f'{g.get("name", g.id)} has a game profile (iOS) but is not ported to Android yet (an experimental port tries it with that profile)'
        return info
    info.update(android=profiles.entry(g, ap).as_dict(), supported=True)
    if ap.status == 'wip': info['reason'] = f'{g.get("name", g.id)} is a work in progress: it plays, but parts of it are missing (the Games table in README.md says which)'
    if pack not in builds:
        info['reason'] = (info['reason'] + '; ' if info['reason'] else '') + f'{pack} is not a version the profile was brought up on ({", ".join(builds)}): it is packed from a derived profile, without that version\'s fixes'
    return info


def _has_network(host='api.nuget.org', port=443, timeout=3):
    """Whether the packages can be fetched: a restore that waits for a name server that never answers looks like
    a build that never ends"""
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def _packages_cached():
    """The NuGet packages the shader translator needs, already in the cache: the restore does not need the network
    then"""
    root = Path(os.environ.get('NUGET_PACKAGES', str(Path.home() / '.nuget' / 'packages')))
    return all((root / p).is_dir() for p in
               ('humanizer', 'msgpack.cli', 'gommon', 'microsoft.io.recyclablememorystream'))


def on_android():
    """The porter running on an Android phone (the phone app's own port): the device is this machine, so the game's own code runs here, with no adb and no second device.
    NX2A_ON_DEVICE forces the answer (1 yes, 0 no), to try the other path on a computer"""
    v = os.environ.get('NX2A_ON_DEVICE')
    if v is not None: return v not in ('0', '', 'no', 'false')
    return Path('/system/build.prop').is_file() or os.environ.get('ANDROID_ROOT') == '/system'


def volume_of(path):
    """The filesystem of a path, by its nearest existing parent (not necessarily the physical storage pool)."""
    p = Path(path)
    while not p.exists() and p.parent != p: p = p.parent
    try: dev = os.stat(p).st_dev
    except OSError: return None
    return dev or None


def shares_disk_budget(a, b):
    """Android's /data and emulated /sdcard use the same bytes even though FUSE gives them different st_dev values."""
    def on_userdata(path):
        p = str(Path(path).resolve())
        return (p == '/data' or p.startswith('/data/') or p.startswith('/storage/emulated/')
                or p.startswith('/mnt/user/') or p.startswith('/mnt/runtime/default/emulated/'))

    if resources.is_android():
        # On a real phone these exist; on mocked / not-yet-created paths, a nearest-parent
        # st_dev comparison can falsely group a removable card with /data.
        if on_userdata(a) and on_userdata(b): return True
        if on_userdata(a) != on_userdata(b): return False
    left, right = volume_of(a), volume_of(b)
    return left is not None and left == right


def oodle_where(tools):
    """Where the game's own Oodle decoder runs: 'local' when the porter is on the phone app (the device is this machine), 'device' when adb and a device are there, else None"""
    if on_android(): return 'local'
    return 'device' if tools.get('adb') else None


def oodle_job(roms, tmp):
    """Every Oodle entry of the GFPAKs and of the Trinity packs in one job file (DMOJ: u32 count, then per record u32 compressed length, u32 raw length and the compressed bytes).
    → the records (label, archive size, entry index) in order, and the job file. A Trinity file's index is (pack offset, index in the pack)"""
    recs, job = [], tmp / 'job.bin'
    with open(job, 'wb') as jf:
        jf.write(b'DMOJ' + struct.pack('<I', 0))
        for rom in roms:
            for p in sorted(rom.rglob('*.gfpak')):
                with p.open('rb') as f:
                    if f.read(8) != b'GFLXPACK':
                        continue
                    label = '/' + p.relative_to(rom).as_posix()
                    with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
                        n, _, fo = struct.unpack_from('<IIQ', d, 0x10)
                        for i in range(n):
                            ct, usz, csz, off = struct.unpack_from('<2xHII4xQ', d, fo + 0x18 * i)
                            if ct != 3:
                                continue
                            jf.write(struct.pack('<II', csz, usz))
                            # Map the archive for table lookup. Stream payloads
                            # to keep resident memory independent of member size.
                            remaining = max(0, min(csz, len(d) - off))
                            if remaining:
                                f.seek(off)
                                while remaining:
                                    chunk = f.read(min(remaining, CHUNK_BYTES))
                                    if not chunk:
                                        raise OSError(f'Short read while building Oodle job from {p}')
                                    jf.write(chunk)
                                    remaining -= len(chunk)
                            recs.append((label, len(d), i))
            for p in sorted(rom.rglob('*.trpfs')):
                if (packs := trinity.packs(str(p))) is None: continue
                label = '/' + p.relative_to(rom).as_posix()
                with open(p, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
                    for off, _, _ in packs:
                        for k, _, comp, n, st, sz in trinity.pack_files(d, off):
                            if comp == 3: jf.write(struct.pack('<II', sz, n)); jf.write(d[st:st + sz]); recs.append((label, len(d), (off, k)))
        jf.seek(4); jf.write(struct.pack('<I', len(recs)))
    return recs, job


def save_ue_streams(path, streams):
    """Read a DMOR reply in request order and publish complete streams to the retry cache."""
    got = 0
    with path.open('rb') as result:
        size = os.fstat(result.fileno()).st_size
        if result.read(8) != b'DMOR' + struct.pack('<I', len(streams)):
            raise BuildError("the game's Oodle decoder answered for other streams than it was given")
        for (_, expected), destination in streams.items():
            word = result.read(4)
            if len(word) != 4:
                raise BuildError("the game's Oodle decoder returned a truncated Unreal stream header")
            length = struct.unpack('<I', word)[0]
            if length in (0, 0xffffffff):
                continue
            if length > size - result.tell():
                raise BuildError("the game's Oodle decoder returned a truncated Unreal stream")
            if length != expected:
                result.seek(length, os.SEEK_CUR)
                continue
            pending = destination.with_suffix('.partial')
            with pending.open('wb') as saved:
                remaining = length
                while remaining:
                    chunk = result.read(min(remaining, 1 << 20))
                    if not chunk:
                        raise BuildError("the game's Oodle decoder returned a truncated Unreal stream")
                    saved.write(chunk)
                    remaining -= len(chunk)
            pending.replace(destination)
            got += 1
        if result.read(1):
            raise BuildError("the game's Oodle decoder returned trailing Unreal stream data")
    return got


def oodle_result(tmp, recs, why='', where=''):
    """The decoder's answer (DMOR: u32 count, then per record u32 decoded length — 0 failed, 0xffffffff left out, no BNSH in it — and the decoded bytes): the entries that hold a
    BNSH shader, written back as the split's decoded folders (shader_split.py gfpak_decoded, trpfs_decoded) → the folder. The answer is read in ranges, not as one buffer: a
    4.4 GB job's decoded payloads never all sit in RAM"""
    by = {}   # label → (archive size, {index: (offset in job.out, length)})
    with (tmp / 'job.out').open('rb') as result:
        total = os.fstat(result.fileno()).st_size; head = result.read(8)
        if len(head) != 8 or head[:4] != b'DMOR' or struct.unpack_from('<I', head, 4)[0] != len(recs):
            raise BuildError(f"the game's Oodle decoder {where} answered for other entries than it was given")
        for label, size, i in recs:
            word = result.read(4)
            if len(word) != 4: raise BuildError(f"the game's Oodle decoder {where} returned a truncated result for {label} entry {i}")
            n = struct.unpack('<I', word)[0]
            ent = by.setdefault(label, (size, {}))[1]
            if n == 0xffffffff: continue
            if n == 0: raise BuildError(f"the game's Oodle decoder {where} failed on {label} entry {i}")
            off = result.tell()
            if n > total - off: raise BuildError(f"the game's Oodle decoder {where} returned a truncated result for {label} entry {i}")
            ent[i] = (off, n); result.seek(n, os.SEEK_CUR)
        dec = tmp / 'decoded'; dec.mkdir()
        for label, (size, ent) in by.items():
            trpfs = label.endswith('.trpfs')
            with (dec / (label.lstrip('/').replace('/', '__') + '.dec')).open('wb') as out:
                out.write((b'DTPD' if trpfs else b'DGFD') + struct.pack('<QI', size, len(ent)))
                for i, (off, n) in sorted(ent.items()):
                    out.write(struct.pack('<QII', *i, n) if trpfs else struct.pack('<II', i, n))
                    result.seek(off)
                    while n:
                        chunk = result.read(min(n, 1 << 20))
                        if not chunk: raise BuildError(f"the game's Oodle decoder {where} returned a truncated result for {label} entry {i}")
                        out.write(chunk); n -= len(chunk)
    nsp.rmtree(tmp / 'job.out')
    say(f"shaders in Oodle-compressed archives ({why}): {len(recs):,} entries decoded by the game's own decoder {where}, "
        f"{sum(len(e) for _, e in by.values()):,} of them hold shaders")
    return dec


class Port:
    def __init__(self, opts):
        self.o = opts
        self.cfg = config.load()
        self.result = {}
        self.unpacked = {}   # NSZ / XCZ → its NSP in <build folder>/tmp/dumps/, while the port needs it

    # ---- the whole port ----
    def run(self):
        try: return self._run()
        except (BuildError, KeyboardInterrupt): raise
        except Exception:   # a bug: the whole traceback goes into the build folder's logs, which a bug report zips (the GUI shows only its last line; issue #161 had just "KeyError: 6")
            work = getattr(self, 'work', None)
            if work:
                try:
                    (work / 'logs').mkdir(parents=True, exist_ok=True)
                    (work / 'logs' / 'crash.log').write_text(traceback.format_exc(), encoding='utf-8')
                    say(f'[RED] porter stopped on an error it does not expect; the traceback is in {work / "logs" / "crash.log"} (add it to a bug report)')
                except OSError: pass
            raise
        finally:
            pack = getattr(self, 'direct_romfs_pack', None)
            if pack is not None:
                try:
                    direct_romfs.discard_pending(pack, self.direct_romfs_identity)
                except OSError as e:
                    say(f'[RED] could not remove incomplete RomFS extraction: {e}')

    def _run(self):
        o = self.o
        if o.collection_product and (not o.program or not o.self_contained or o.app or o.install or o.game_update):
            raise BuildError('collection product requires explicit program/version, self-contained staging and no install/update')
        expected = os.environ.get('NX2A_PLAYER_API_REVISION')
        if expected is not None and expected != str(PLAYER_API_REVISION):
            raise BuildError('The porting environment does not match this app. Refresh the environment before porting.')
        o.folder = Path(o.folder).expanduser().resolve()
        o.game = None
        if o.folder.is_file():    # the game file that was picked: its folder holds the updates and the DLC
            o.game = o.folder
            o.folder = o.folder.parent
        if not o.folder.is_dir(): raise BuildError(f'not a folder: {o.folder}')
        version_code('v0', o.vercode_offset); alias_headroom_gb(o.alias_headroom)   # an offset or headroom out of range fails now, not after the shaders
        if o.vulkan_driver:
            o.vulkan_driver = Path(o.vulkan_driver).expanduser().resolve()
            if not o.vulkan_driver.is_file() or o.vulkan_driver.suffix != '.so': raise BuildError(f'--vulkan-driver: not a .so library: {o.vulkan_driver}')
        if o.vulkan_driver_dir:
            o.vulkan_driver_dir = Path(o.vulkan_driver_dir).expanduser().resolve()
            if not o.vulkan_driver_dir.is_dir(): raise BuildError(f'--vulkan-driver-dir: not a folder: {o.vulkan_driver_dir}')
            if not self.drivers(): raise BuildError(f'--vulkan-driver-dir: no .so library in {o.vulkan_driver_dir}')
        if o.shared_font:
            o.shared_font = Path(o.shared_font).expanduser().resolve()
            if not o.shared_font.is_file() or o.shared_font.suffix.lower() != '.ttf': raise BuildError(f'--shared-font: not a .ttf font: {o.shared_font}')
        if fw := o.firmware or self.cfg.get('firmware'):
            o.firmware = Path(fw).expanduser().resolve()
            if not o.firmware.is_dir(): raise BuildError(f'--firmware: not a folder: {o.firmware}')
        keys = o.keys or self.cfg.get('keys')
        if not keys: raise BuildError('no prod.keys: give -k / --keys, or set it once with `porter config keys <path>`')
        o.keys = Path(keys).expanduser().resolve()
        try: self.tools = toolchain.require(self.cfg, str(o.keys), adb=o.install)
        except toolchain.ToolError as e: raise BuildError(str(e)) from e
        o.out = Path(o.out or self.cfg.get('out') or o.folder).expanduser().resolve()
        # the chosen dotnet first on PATH, in this process too: Windows finds a program by the parent's PATH, not the one passed to the child (upstream runs `dotnet` by name)
        os.environ['PATH'] = os.pathsep.join([str(self.tools['dotnet'].parent), os.environ.get('PATH', '')])
        os.environ['DOTNET_ROOT'] = str(toolchain.dotnet_root(self.tools['dotnet']))   # where nx_extract.exe's apphost looks for the runtime (else the system's, which may lack .NET 10)
        # PYTHONUTF8: the engine's tools write their tables with open() and no encoding, which is the ANSI code page on Windows (shader_split.py's "→" failed)
        self.requested_jobs = o.jobs
        android = resources.is_android()
        total_mb, available_mb = resources.memory_mb() if android else (None, None)
        o.jobs = resources.safe_jobs(o.jobs, total_mb=total_mb, available_mb=available_mb, android=android)
        if android:
            if total_mb and available_mb is not None:
                say(f'Android memory budget: {total_mb / 1024:.1f} GiB RAM, {available_mb / 1024:.1f} GiB available; {o.jobs} worker(s)')
            else:
                say(f'Android memory budget: RAM unavailable; {o.jobs} worker(s)')
        elif self.requested_jobs != o.jobs:
            say(f'worker count: {o.jobs}')
        self.env = dict(os.environ, J=str(o.jobs), PYTHONIOENCODING='utf-8', PYTHONUTF8='1', DOTNET_CLI_TELEMETRY_OPTOUT='1')
        # The build tools' own libraries (the toolchain's libshaderc for glslc): the tools are run with the environment the
        # guest has, whose library path holds the rootfs's libraries only, and the tools' own RPATH may point elsewhere
        if tc := Path(os.environ.get('NX2A_REPO', '')) / 'toolchain':
            if (tc / 'lib').is_dir():
                self.env['LD_LIBRARY_PATH'] = os.pathsep.join([str(tc / 'lib'), self.env.get('LD_LIBRARY_PATH', '')]).rstrip(os.pathsep)

        try:
            self.inputs()
            PROG.plan(1 + len(self.versions) + bool(self.fam['dlc']) + bool(o.firmware and self.ap.sysdata) + bool(o.fps60) + 6 - bool(o.collection_product) + bool(o.install))   # nx_extract, the versions, DLC, system data, 60 fps, rewrite / split / shaders / host / optional APK / data, install
            self.extract()
        finally: self.drop_unpacked()   # a failed run leaves no decompressed dumps behind either
        self.check_graphics()
        self.fps_unlock()
        self.rewrite()
        if o.install: self.pull_captures()
        self.shaders()
        self.host()
        # A self-contained APK embeds the finished data pack, so build the pack before assembling the APK.
        self.data()
        self.apk()
        if o.install: self.install()
        nsp.rmtree(self.work / 'tmp')
        self.result.update(title_id=self.g.id, name=self.app_name, package=self.package, version=self.pkg_ver, display=self.display, language=self.lang,
                           status=self.ap.status, derived=bool(self.derived), installed=bool(o.install))
        artifacts = [self.result[k] for k in ('apk', 'data') if self.result.get(k)]
        say('done: ' + (', '.join(artifacts) if artifacts else 'no exported artifact'))
        if self.derived: say(f'[RED] {self.derived}: the port is built from a derived profile and may not run as the profile\'s tested version does'
                             + (f'; {self.derived_mem}' if self.derived_mem else ''))
        for x in self.lost: say(f'[RED] {x}')
        return self.result

    # ---- inputs: the folder's games and versions, the profile, the version to pack ----
    def inputs(self):
        o = self.o
        say(f'game folder: {o.folder}' + (f' (game: {o.game.name})' if o.game else ''))
        self.app, self.fam = nsp.scan_nsps(o.folder, dumps.EXTS, o.keys, o.game)
        tid = f'{self.app:016X}'
        # the build folder: where the port's own programs run and where the game is unpacked. On a phone it
        # cannot be next to the game (Android does not let an app run a program on the shared storage), so
        # NX2A_WORK points at the app's own folder.
        root = Path(os.environ.get('NX2A_WORK', '')).expanduser() if os.environ.get('NX2A_WORK') else o.folder
        self.work_root = root
        self.work = root / f'{tid}_build'
        if o.game_update:
            self.select_game_update(tid)
        if self.work.is_dir() and not getattr(o, 'program', ''):
            say(f'checking cached build products in {self.work}')
        if getattr(o, 'program', ''):
            g, ap = self.prepare_explicit_program()
            tid = g.id
        else:
            g, ap = profiles.by_title(self.app)
        self.provisional = False
        if o.self_contained and not getattr(o, 'collection_product', False):
            # Earlier APK attempts staged multi-gigabyte temporary files in the private work folder.
            # In particular an ENOSPC killed zipfile.write without deleting nx2a-data.zip.
            old = self.work / 'android'
            for name in ('nx2a-data.zip', 'nx2a-data.sha256', 'nx2a-export-mode'):
                (old / name).unlink(missing_ok=True)
            if g and ap:
                stem = app_stem(g, o.app_name or g.get('name', ''))
                # Keep a completed -data folder. The installed game may
                # still use it, or a split fallback can reuse it.
                self.cleanup_interrupted_archive(stem)
        if not (g and ap):
            what = f'no game profile for {tid}' if not g else f'{g.get("name", g.id)} ({g.id}) has a game profile but is not ported to Android yet (no android.tsv in {g.dir})'
            if not o.experimental: raise BuildError(f'{what}: --experimental tries it anyway (profiles: `porter profiles`)')
            if self.fam.get('merged') and not getattr(self, 'program_selection', None):
                self.inspect_merged_versions()
            g, ap = self.experimental_profile(g, tid)
        if getattr(self, 'program_selection', None):
            if (g.id != f'{self.program_selection.program:016X}' or
                    g.get('program_of', '').upper() != ('' if self.program_selection.index == 0 else f'{self.app:016X}') or
                    g.get('program_id', '').upper() != g.id or
                    o.version not in g.builds() or
                    set(nsp.profile_shader_versions(g, o.version)) != {o.version}):
                raise BuildError('cached experimental program profile no longer matches the verified selection; regenerate it')
        self.g, self.ap = g, ap
        self.package = o.package or ap.package
        if not re.fullmatch(r'[a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)+', self.package): raise BuildError(f'not a package name: {self.package}')
        say(f'game profile: {g.id} {g.get("name", "")} (Android: {ap.status}' + (f', tested on {ap.tested}' if ap.tested else '') + ')')
        builds, need = g.builds(), g.words('shader_versions')
        # CNMT is the version authority. Standard NSZ/XCZ retain meta NCAs
        # and program header regions; inventory does not decompress payloads.
        if self.fam.get('merged') and 'merged_versions' not in self.fam:
            self.inspect_merged_versions()
        # A provisional merged survey deliberately read embedded content.
        # A same-version sibling update must not replace the surveyed source.
        have = nsp.nsp_versions(self.fam, builds, embedded_only=True) if (
            self.provisional and self.fam.get('merged')) else nsp.nsp_versions(self.fam, builds)
        self.derived, self.derived_mem, self.lost = '', '', []
        if self.provisional:   # the version the survey saw
            self.pkg_ver = o.version or g.get('package')
            if self.pkg_ver not in builds: raise BuildError(f'the version to pack must be one the provisional profile registers: {", ".join(builds)}')
            if self.pkg_ver not in have: raise BuildError(f'provisional profile version {self.pkg_ver} is not in the selected dump; regenerate the profile for an available version')
        else:
            self.pkg_ver = o.version or max(have, key=nsp.vnum)
            if self.pkg_ver not in have: raise BuildError(f'the version to pack ({self.pkg_ver}) is not in the folder, which holds {", ".join(sorted(have, key=nsp.vnum))}')
            if self.pkg_ver in builds: need = nsp.profile_shader_versions(g, self.pkg_ver)
            if self.pkg_ver not in builds: self.derived = f'{self.pkg_ver} is not a version game profile {g.id} registers ({", ".join(f"{v} {b["display"]}" for v, b in builds.items())})'
            elif not all(v in have for v in need): self.derived = f'the folder has no {", ".join(v for v in need if v not in have)}, whose files the profile\'s shader tables were made from'
            if self.derived: say(f'{self.derived}: packing {self.pkg_ver} from a profile derived from it')
        if o.game_update and self.derived:
            raise BuildError(f'This game update needs a supported profile and its source dumps: {self.derived}.')
        self.versions = [self.pkg_ver] if self.derived else need + ([self.pkg_ver] if self.pkg_ver not in need else [])
        if o.game_update:
            # Older sibling updates are useful only if they supply a version used by the profile.
            needed = {have[v] for v in self.versions}
            self.fam['updates'] = [(v, p) for v, p in self.fam['updates'] if p in needed]
        self.have = have
        # Resolve the final split-export destination before looking for earlier data.
        if not o.app and not o.self_contained:
            safe_out = public_split_export_dir(o.out)
            if safe_out != o.out:
                say(f'game APK and data must be exported to public storage: {safe_out}')
                o.out = safe_out
        self.previous_companion = None if getattr(self, 'program_selection', None) else self.find_previous_companion()
        if not getattr(self, 'program_selection', None):
            self.prepare_direct_romfs()
        self.check_space()
        self.aw = self.work / 'android'; self.logs = self.work / 'logs'
        for d in (self.aw, self.logs, self.work / 'tmp'): d.mkdir(parents=True, exist_ok=True)
        # DM_GAME picks the profile for every tool; WORK keeps their temporary folders inside the build folder (the shader translator writes thousands of files)
        self.env.update(DM_GAME=g.id, DM_ROOT=str(self.work), WORK=str(self.work / 'tmp'))


    def prepare_explicit_program(self):
        """Resolve an exact program before any profile or data reuse.

        Collection products include program 0 and require the complete declared
        collection roster. Standalone exports remain secondary-only. Neither
        path surveys or derives an unrelated profile.
        """
        o = self.o
        product = getattr(o, 'collection_product', False)
        if (not o.self_contained or o.app or o.game_update or o.package or
                o.allow_damaged_media or not re.fullmatch(r'v[0-9]{1,10}', o.version or '')):
            raise BuildError('--program requires --self-contained-apk, an explicit -p v<N>, strict extraction and no package/update override')
        if not re.fullmatch(r'[0-9a-fA-F]{16}', o.program):
            raise BuildError('--program requires a 16-digit secondary program title ID')
        pid, version = int(o.program, 16), nsp.vnum(o.version)
        if not (0 if product else 1) <= pid - self.app <= 255 or version > 0xffffffff:
            raise BuildError('program must belong to the selected application and version must fit uint32')
        tid = f'{pid:016X}'
        g, ap = profiles.by_title(pid)
        owner = '' if pid == self.app else f'{self.app:016X}'
        if (not g or g.id != tid or g.get('program_id', '').upper() != tid or
                g.get('program_of', '').upper() != owner):
            raise BuildError(f'no matching program profile for {tid} in application {self.app:016X}')
        parent = None
        if product:
            parent, _ = (g, ap) if pid == self.app else profiles.by_title(self.app)
            if (not parent or parent.id != f'{self.app:016X}' or
                    parent.get('program_id', '').upper() != parent.id or parent.get('program_of', '') or
                    o.version not in parent.builds()):
                raise BuildError('collection product requires an exact parent profile and registered version')
        if o.version not in g.builds() or set(nsp.profile_shader_versions(g, o.version)) != {o.version}:
            raise BuildError('explicit program port requires a registered build and shader inputs for exactly the requested content version')
        if not ap and not o.experimental:
            raise BuildError(f'{tid} has no Android registration; use --experimental to test the existing profile')
        probe = self.work_root / 'programs' / f'{self.app:016X}' / tid / 'probe'
        logs = probe / 'logs'
        nx = nsp.build_nx_extract(NXNATIVE, probe, logs, self.env)
        base, merged = self.fam['base'], bool(self.fam.get('merged'))
        # For merged content select only the verified embedded version; for
        # separate content verify each candidate's actual CNMT, not its name.
        candidates = [None] if merged or version == 0 else list(dict.fromkeys(p for _, p in self.fam['updates']))
        matches = []
        for index, update in enumerate(candidates):
            original = {p: self.program_source_stat(p) for p in (base, update) if p is not None}
            output = logs / f'inventory_{index}.log'
            nsp.run(programs.inventory_args(nx, o.keys, base, update, merged=merged), output, env=self.env)
            try:
                inventory = programs.parse_inventory(output.read_text(encoding='utf-8'), self.app)
            except (OSError, ValueError) as e:
                raise BuildError(f'invalid program inventory: {e}') from e
            if version in inventory:
                try:
                    selection = programs.select_program(inventory, version, pid)
                    if product:
                        collection.plan(inventory, self.app, version, parent.words('programs', ''))
                except ValueError as e:
                    raise BuildError(str(e)) from e
                matches.append((selection, update, original))
        if len(matches) != 1:
            raise BuildError('requested program version does not resolve to exactly one source; choose unambiguous base/update dumps')
        selection, update, original = matches[0]
        try:
            digests = {p: programs.source_digest(p) for p in original}
            if any(self.program_source_stat(p) != sig for p, sig in original.items()):
                raise ValueError('program source changed during discovery')
            # Include managed assemblies and dependencies, not only apphost.
            extractor = nsp.fingerprint(('files', sorted(p for p in nx.parent.rglob('*') if p.is_file())))
            key = programs.cache_identity(selection, digests[base], digests.get(update), extractor, merged=merged)
            if product:
                self.collection_source_key = collection.source_set_key(self.app, version, digests[base], digests.get(update), extractor, merged=merged)
        except (OSError, ValueError) as e:
            raise BuildError(f'cannot establish program extraction identity: {e}') from e
        self.program_selection, self.program_key = selection, key
        self.program_originals = original
        self.work = programs.cache_dir(self.work_root, selection) / key
        self.work.mkdir(parents=True, exist_ok=True)
        tools = self.work / 'tools' / 'nx_extract'
        nsp.rmtree(tools)
        shutil.copytree(nx.parent, tools)
        if nsp.fingerprint(('files', sorted(p for p in tools.rglob('*') if p.is_file()))) != extractor:
            raise BuildError('program extractor copy does not match the verified tool identity')
        self.update_extractor = tools / nx.name
        if merged:
            self.fam['merged_versions'] = [version] if version == 0 else [0, version]
            self.fam['updates'] = []
        else:
            self.fam['updates'] = [(version, update)] if update is not None else []
        # The application remains the DLC family. APK identity and all build
        # products belong to this program, never to the launcher.
        if product:
            o.package = f'org.nx2a.t{self.app:016x}'
            say(f'collection product {tid} of {self.app:016X}, {o.version} ({selection.source}); not an APK')
        else:
            o.package = f'org.nx2a.t{tid.lower()}'
            o.out = public_split_export_dir(o.out) / f'program-{tid}'
            o.out.mkdir(parents=True, exist_ok=True)
            say(f'isolated secondary program {tid} of {self.app:016X}, {o.version} ({selection.source}); not a collection APK')
        return g, ap

    @staticmethod
    def program_source_stat(path):
        s = Path(path).stat()
        return s.st_dev, s.st_ino, s.st_size, s.st_mtime_ns, s.st_ctime_ns

    def check_program_sources(self):
        try:
            changed = any(self.program_source_stat(p) != sig for p, sig in self.program_originals.items())
        except OSError as e:
            raise BuildError(f'program source is no longer readable: {e}') from e
        if changed:
            raise BuildError('program source changed after inventory; restart the port')

    def program_extraction_matches(self, dst, version):
        try:
            if (dst / '.program-selection').read_text(encoding='utf-8').strip() != self.program_key:
                return False
            marker = self.g.get('romfs_marker')
            return ((dst / 'ExeFS/main').is_file() and (dst / 'RomFS' / marker).exists() and
                    not (dst / 'romfs_integrity_warnings.txt').exists() and
                    not nsp.build_mismatch(dst, version, self.g))
        except (OSError, ValueError):
            return False

    def extract_selected_program(self, nx, ex, version, base, update):
        dst = ex / version
        self.check_program_sources()
        if self.program_extraction_matches(dst, version):
            PROG.stage(f'extract {version}'); PROG.end('reused (exact program identity)')
            return dst
        tmp = ex / (version + '.partial')
        nsp.rmtree(tmp)
        log = self.logs / f'extract_{version}.log'
        merged = update == base
        PROG.stage(f'extract {version} program {self.program_selection.program:016X}')
        try:
            args = programs.extraction_args(nx, self.o.keys, base, None if merged else update,
                                            tmp, self.program_selection, merged=merged)
            nsp.run(args, log, env=self.env)
            programs.verify_receipt(log.read_text(encoding='utf-8'), self.program_selection)
            if (not (tmp / 'ExeFS/main').is_file() or
                    not (tmp / 'RomFS' / self.g.get('romfs_marker')).exists() or
                    (tmp / 'romfs_integrity_warnings.txt').exists()):
                raise BuildError('selected program extraction lacks verified executable or RomFS marker')
            nsp.require_64bit(tmp / 'ExeFS', self.g.id)
            if bad := nsp.build_mismatch(tmp, version, self.g):
                raise BuildError(f'selected program executable inputs do not match registered builds: {"; ".join(bad)}')
            self.check_program_sources()
            (tmp / '.program-selection').write_text(self.program_key + '\n', encoding='utf-8')
            nsp.swap_in(tmp, dst)
        except (OSError, ValueError) as e:
            nsp.rmtree(tmp)
            raise BuildError(f'cannot verify selected program extraction: {e}') from e
        except BaseException:
            nsp.rmtree(tmp)
            raise
        PROG.end('verified program receipt and builds')
        return dst

    def inspect_merged_versions(self):
        logs = self.work / 'logs'
        nx = nsp.build_nx_extract(NXNATIVE, self.work, logs, self.env)
        self.update_extractor = nx
        output = logs / 'merged_metadata.log'
        nsp.run([nx, self.o.keys, '--merged-meta', self.fam['base']], output, env=self.env)
        versions = nsp.parse_merged_versions(output.read_text(), self.app)
        self.fam['merged_versions'] = versions
        say('verified merged content versions: ' + ', '.join(f'v{v}' for v in versions))

    def select_game_update(self, title):
        o, request = self.o, self.o.game_update
        if title != request.title or o.game is None:
            raise BuildError(f'The original base dump must belong to title {request.title}.')
        header_key = nsp.header_key(o.keys)
        if not header_key:
            raise BuildError('The selected prod.keys needs header_key to identify the original base dump.')
        base_titles = nsp.meta_titles(o.game, header_key)
        if int(title, 16) not in base_titles or (request.patch is not None and (int(title, 16) | 0x800) in base_titles):
            raise BuildError(f'Choose an original base dump for {title} without an update merged into it.')
        self.fam['base'] = o.game
        if request.patch is not None:
            self.fam.pop('merged', None)

        # Scope cached extraction to exact source files. An interrupted update may
        # be resumed, but a normal build or another update cannot supply its results.
        paths = {o.game, *(p for _, p in self.fam['updates']),
                 *(p for _, _, p in self.fam['dlc']), *request.dlc}
        if request.patch is not None: paths.add(request.patch)
        if request.old_apk is not None: paths.add(request.old_apk)
        identity = [(str(p), p.stat().st_size, p.stat().st_mtime_ns) for p in sorted(paths)]
        suffix = hashlib.sha256(repr(identity).encode()).hexdigest()[:24]
        self.work = self.work.with_name(f'{title}_update_{suffix}')
        logs = self.work / 'logs'
        nx = nsp.build_nx_extract(NXNATIVE, self.work, logs, self.env)
        self.update_extractor = nx
        if request.patch is not None:
            output = logs / 'update_metadata.log'
            nsp.run([nx, o.keys, '--patch-meta', request.patch], output, env=self.env)
            match = re.search(r'^patch ([0-9A-F]{16}) (\d+) ([0-9A-F]{16})$', output.read_text(), re.M)
            if not match:
                raise BuildError('Could not read the update title and version from its content meta.')
            patch_title, number, application = match.groups()
            if application != title or int(patch_title, 16) != (int(title, 16) | 0x800):
                raise BuildError(f'This game update belongs to title {application}. The selected port is {title}.')
            version = f'v{number}'
            if nsp.vnum(version) < nsp.vnum(request.old_version) or (version == request.old_version and not request.dlc):
                raise BuildError(f'Game update {version} must be newer than the selected port ({request.old_version}).')
        else:
            if not request.dlc:
                raise BuildError('Choose a game update or at least one DLC file.')
            version = request.old_version
        game, android = profiles.by_title(self.app)
        if not (game and android and version in game.builds()):
            raise BuildError(f'Game update {version} has no supported Android build for title {title}.')
        code = version_code(version)
        ceiling = min(code + VERCODE_OFFSET_MAX, 2147483647)
        floor = max(request.version_floor, signing.saved_version_floor(request.key, o.package))
        if code > ceiling or floor > ceiling:
            raise BuildError(f'Game update {version} cannot meet Android version code {floor} without exceeding {ceiling}.')
        # Explicit DLC selections replace auto-discovery, not installed DLC.
        # Validate their CNMT parent and minimum version before extraction.
        if request.dlc:
            from porter.update_content import parse_aoc_metadata
            selected, seen = [], set()
            for i, path in enumerate(request.dlc):
                output = logs / f'aoc_metadata_{i}.log'
                nsp.run([nx, o.keys, '--aoc-meta', path], output, env=self.env)
                for tid, ver in parse_aoc_metadata(output.read_text(), self.app, nsp.vnum(version)):
                    index = tid - self.app - 0x1000
                    if index in request.old_dlc or tid in seen:
                        raise BuildError(f'DLC {tid:016X} is already installed or selected; add only new content.')
                    seen.add(tid)
                    selected.append((tid, ver, path))
            self.fam['dlc'] = selected
        elif request.old_dlc:
            # Retain the old DLC byte-for-byte rather than guessing its version
            # from sibling filenames. Ordinary game updates may add new siblings.
            self.fam['dlc'] = [(t,v,p) for t,v,p in self.fam['dlc']
                               if t - self.app - 0x1000 not in request.old_dlc]
        o.vercode_offset = max(0, floor - code)
        o.version = version
        if request.patch is not None:
            self.fam['updates'] = [(v, p) for v, p in self.fam['updates']
                                   if p != request.patch and v != int(number)]
            self.fam['updates'].append((int(number), request.patch))

    def find_previous_companion(self):
        """Recognize a completed companion of the exact title/package/version.

        The old data pack may outlive the app-private build workspace. It is a
        read-only source until the extractor has verified the RomFS bytes.
        """
        if self.o.app or self.o.self_contained: return None
        filename = f'{app_stem(self.g, self.o.app_name or self.g.get("name", ""))}-data'
        roots = [self.o.out, public_split_export_dir(self.o.out),
                 self.o.folder, self.work_root.parent / 'ports',
                 self.o.folder / 'nx2android-ports',
                 Path('/storage/emulated/0/Download/nx2android-ports')]
        if private_ports := os.environ.get('NX2A_PREVIOUS_PACK_DIR'):
            roots.append(Path(private_ports))
        seen = set()
        for root in roots:
            root = Path(root)
            # Legacy exporter names can change with the application label;
            # manifest title/package/version, not the directory name, is authority.
            candidates = [root / filename]
            if root.is_dir():
                candidates += sorted(root.glob('*-data'))
            for path in candidates:
                if str(path) in seen: continue
                seen.add(str(path))
                if path.is_symlink() or not path.is_dir(): continue
                man = datapack.read_manifest(path)
                if man is None and resources.is_android():
                    man = direct_romfs.ready_receipt(path)
                if not isinstance(man, dict): continue
                if (man.get('title_id') != self.g.id or
                        man.get('package') != self.package or
                        man.get('version') != self.pkg_ver):
                    say(f'previous data folder title/package/version differs; not reused: {path}')
                    continue
                rom = path / 'RomFS'
                marker = self.g.get('romfs_marker')
                if (not marker or rom.is_symlink() or not rom.is_dir() or
                        not (rom / marker).is_file()):
                    say(f'previous data folder lacks a readable uncompressed RomFS: {path}')
                    continue
                say(f'previous companion data found for {self.pkg_ver}: {path} '
                    '(verifying RomFS before reusing)')
                return path
        say(f'no reusable companion data found for {self.g.id} {self.pkg_ver}; '
            f'searched: {", ".join(str(x) for x in roots)}')
        return None

    def prepare_direct_romfs(self):
        """Extract raw RomFS once, directly into an unpublished companion.

        The Android builder now discards completed private workspaces. Emulated
        shared storage cannot hard-link private files even on the same userdata
        volume. Keep the generated game bytes where the final pack needs them.
        """
        o = self.o
        if (not resources.is_android() or o.app or o.self_contained or o.game_update
                or o.allow_damaged_media or getattr(self.ap, 'romfs_zstd', False)
                or not self.g.get('romfs_marker')
                or not (self.g.get('ipa') or o.app_name)
                or not shares_disk_budget(o.out, self.work)):
            return
        stem = app_stem(self.g, o.app_name or self.g.get('name', ''))
        dst = o.out / f'{stem}-data'
        # An interrupted pack may contain hours of copied assets. Let the
        # packer verify and resume it rather than deleting it on a retry.
        partial = dst.with_name(dst.name + '.partial')
        if partial.is_dir() and not partial.is_symlink():
            say(f'preserving resumable companion staging: {partial}')
            return
        if self.previous_companion is not None:
            return
        extracted = self.work / 'extract' / self.pkg_ver
        if ((extracted / 'ExeFS/main').is_file() and
                (extracted / 'RomFS' / self.g.get('romfs_marker')).is_file()):
            return
        identity = dict(title_id=self.g.id, package=self.package, version=self.pkg_ver)
        if direct_romfs.begin(dst, identity) is not None:
            self.direct_romfs_pack = dst
            self.direct_romfs_identity = identity
            say(f'direct companion RomFS staging: {dst / "RomFS"} (no second game-sized copy)')

    def restore_companion_romfs(self, nx, ex, version, base, update):
        """Recover ExeFS only; preserve and reference the existing verified RomFS."""
        pack = self.previous_companion
        if pack is None or version != self.pkg_ver: return
        dest, tmp = ex / version, ex / f'{version}.partial'
        if ((dest / 'ExeFS/main').is_file() and
                (dest / 'RomFS' / self.g.get('romfs_marker')).is_file() and nsp.merged_selection_matches(dest, version, base, update)):
            return
        nsp.rmtree(tmp)
        say(f'validating previous data and extracting only executable files for {version}')
        try:
            nsp.run(nsp.extract_args(nx, self.o.keys, base, update, tmp, version) + ['--verify-romfs', pack / 'RomFS'],
                    self.logs / f'verify_romfs_{version}.log', env=self.env)
            if not (tmp / 'ExeFS/main').is_file():
                raise BuildError('input dump yielded no ExeFS/main')
            (tmp / 'RomFS').symlink_to(pack / 'RomFS', target_is_directory=True)
            if not (tmp / 'RomFS' / self.g.get('romfs_marker')).is_file():
                raise BuildError('verified companion RomFS marker is inaccessible')
            if update == base: (tmp / '.merged-selection').write_text(version + '\n')
            nsp.swap_in(tmp, dest)
        except Exception as e:
            nsp.rmtree(tmp)
            raise BuildError(f'cannot safely reuse previous data without a new full extraction: {e}; '
                             'old data was preserved (see verify_romfs log)') from e
        say(f'verified previous RomFS, reused without a second game-sized copy: {pack / "RomFS"}')

    def cleanup_interrupted_archive(self, stem):
        (self.o.out / f'.{stem}.nx2a-data.zip.partial').unlink(missing_ok=True)

    def check_space(self):
        """Stop before extracting when the game folder's drive cannot hold the port: a build folder takes about 1 to 2 times the game files (NEO 7.0 GB of 6.8,
        Viractal 2.7 of 1.4), less what an earlier port left there, plus a margin; an NSZ / XCZ counts as decompressed, and once more for its NSP while it is extracted.
        Only the picked game's files count (its base, its updates, its DLC): the folder may hold other games, which this port never reads.
        The pack is a copy of the game's files (Android's SELinux never lets an app link), so the port needs room for the build's files and for the pack.
        The app's mode copies no RomFS into the pack (the pack points at the build folder's own), so there the build's files are the only copy and the room is half.
        A self-contained export also stages a compressed data archive and the APK; their space is budgeted on the build and output volumes separately."""
        # A verified prior data pack can replace the missing private extraction
        # tree. Actual storage needs remain checked by individual write stages.
        cached = bool(getattr(self, 'previous_companion', None)) or (self.work.is_dir() and (
            any((self.work / 'extract').glob('*/ExeFS/main')) or
            (self.work / 'android/shaders.dmsv').is_file() or
            any((self.work / 'android').glob('patched_*/*'))
        ))
        if cached:
            where = self.work
            while not where.exists() and where.parent != where:
                where = where.parent
            free = shutil.disk_usage(where).free
            if free < (64 << 20):
                raise BuildError(f'less than 64 MiB free in the cached build workspace {self.work}; '
                                 'the prior compiled assets are preserved')
            if getattr(self, 'previous_companion', None):
                say(f'incremental rebuild: prior companion {self.previous_companion}; '
                    'no duplicate RomFS reservation')
            else:
                say(f'incremental build: using existing workspace {self.work}; '
                    'checking additional disk needs when a stage writes new assets')
            return
        fam = self.fam
        files = set([fam['base'], *[p for _, p in fam['updates']], *[p for _, _, p in fam['dlc']]])
        game, temp = sum(dumps.size(f) for f in files), sum(dumps.size(f) for f in files if dumps.compressed(f))
        # A merged dump may supply many DLC IDs; count each physical source once.
        dlc = sum(dumps.size(p) for p in {p for _, _, p in fam['dlc']})
        built = sum(f.stat().st_size for f in self.work.rglob('*') if f.is_file()) if self.work.is_dir() else 0
        # the work folder may not be there yet: the space is the one of the folder that will hold it
        where = self.work
        while not where.exists() and where.parent != where: where = where.parent
        margin = 2**30
        copies = 1 if self.o.app or getattr(self, 'direct_romfs_pack', None) is not None else 2
        # Direct split extraction and app mode store the final RomFS only once.
        pack = None
        if self.o.app:
            getter = getattr(self, 'pack_dir_root', None)   # the space check runs before the profile is known
            if getter is not None:
                try: pack = getter()
                except Exception: pack = None
        else:
            pack = self.o.out   # both standalone APK modes write their artifact and data pack here
        pack_where = pack
        while pack_where is not None and not pack_where.exists() and pack_where.parent != pack_where:
            pack_where = pack_where.parent
        if self.o.self_contained:
            # Only extracted/compiled products need to fit at this stage. The
            # archive and final APK are streamed later on the export volume;
            # reserving both before recompilation makes an otherwise reusable
            # cached build impossible on a nearly full phone.
            need, free = max(0, game + temp - built) + margin, shutil.disk_usage(where).free
            if free < need:
                raise BuildError(f'not enough private work storage for a fresh port: '
                                 f'need about {need / 2**30:.1f} GiB, {free / 2**30:.1f} GiB free')
            say('APK output storage will be checked at export, after cached products have been reused')
            return
        if pack is not None and not shares_disk_budget(pack, where):
            # the pack goes to another volume (the removable card): the build's files stay here, the pack's copy goes there
            need, free = max(0, game + temp - built) + margin, shutil.disk_usage(where).free
            if free < need: raise BuildError(f'not enough disk space on {where.anchor} for the build and APK staging: the port needs about {need / 2**30:.1f} GB more, {free / 2**30:.1f} GB is free')
            output = (dlc if self.o.app else game) + margin
            need, free = output, shutil.disk_usage(pack_where).free
            if free < need:
                item = 'data pack' if self.o.app else 'pack and exported APK'
                raise BuildError(f'not enough disk space for the {item} in {pack}: the port needs about {need / 2**30:.1f} GB more, {free / 2**30:.1f} GB is free')
            return
        need, free = max(0, copies * game + temp - built) + margin, shutil.disk_usage(where).free
        if free < need: raise BuildError(f'not enough disk space on {where.anchor}: the port needs about {need / 2**30:.1f} GB more, {free / 2**30:.1f} GB is free')

    def use_profile_dir(self, pdir, first):   # every tool finds the game's profile in pdir (game.py DM_GAMES_DIR; first: before dm/games)
        dirs = [str(pdir)] + [d for d in os.environ.get('DM_GAMES_DIR', '').split(os.pathsep) if d and d != str(pdir)]
        self.env['DM_GAMES_DIR'] = os.environ['DM_GAMES_DIR'] = os.pathsep.join(dirs)
        if first: self.env['DM_GAMES_FIRST'] = os.environ['DM_GAMES_FIRST'] = '1'

    def experimental_profile(self, g, tid):
        """A profile for a game not ported to Android, in <build folder>/profile/<id>/ (outside the repository): upstream's survey and provisional profile when the game has
        none (scripts/build_ipa_from_nsp.py survey / write_profile, dm/games/profile_guess.py), or a copy of its iOS profile; plus an android.tsv with status experimental.
        A game brought up this way gets its profile into dm/games by hand (docs/ARCHITECTURE.md "Adding a game")"""
        pdir = self.work / 'profile'; d = pdir / tid
        if g is None:
            selected = nsp.merged_survey_version(self.fam, self.o.version or None) if self.fam.get('merged') else None
            if (d / 'game.tsv').is_file():
                if selected is not None:
                    cached = [line.split('\t', 1)[1].strip() for line in (d / 'game.tsv').read_text().splitlines()
                              if line.startswith('package\t')]
                    if cached != [selected]:
                        raise BuildError(f'cached provisional profile does not match embedded {selected}; remove {d / "game.tsv"} to survey again')
                nsp.require_64bit(self.work / f'{tid}_survey/extract/ExeFS', f'{tid}')   # a provisional profile an older porter wrote for a 32-bit game (issue #161)
                say(f'no game profile for {tid}: reusing the provisional profile from the last run ({d}; delete it to survey again)')
            else:
                ups = [] if selected is not None else [p for _, p in sorted(self.fam['updates'], key=lambda u: u[0] or 0)[-1:]]
                # Survey only the selected embedded version; no sibling decompression.
                m = self.unpack([self.fam['base'], *ups])
                fam = dict(self.fam, base=m[self.fam['base']], updates=[(v, m.get(p, p)) for v, p in self.fam['updates']])
                if selected is not None:
                    fam['survey_version'] = selected
                    fam['updates'] = []
                # the survey's scratch is in the port's own folder: the shared storage cannot run programs
                facts = nsp.survey(self.o.folder, self.app, fam, self.o.keys, NXNATIVE, PY, self.env, work_root=self.work)
                facts['survey'] = str(self.work / f'{tid}_survey/survey.md')
                nsp.write_profile(d, self.app, facts)
            self.provisional = True
            say('[RED] provisional game profile: values guessed from the survey, the game may not start')
        elif not (d / 'game.tsv').is_file() or (g.dir / 'game.tsv').stat().st_mtime > (d / 'game.tsv').stat().st_mtime:   # the iOS profile as it is now
            nsp.rmtree(d); shutil.copytree(g.dir, d, ignore=shutil.ignore_patterns('patches.py', '__pycache__'))   # patches.py stays in dm/games, where patch_nso.py finds it
        if not (d / 'android.tsv').is_file():
            (d / 'android.tsv').write_text(f'# Written by porter for an experimental port: the game has not been brought up on Android\nstatus\texperimental\n'
                                          f'package\torg.nx2a.t{tid.lower()}\norientation\tlandscape\n', encoding='utf-8')
        self.use_profile_dir(pdir, first=True)
        g = game.load(tid)
        return g, android_profile.AndroidProfile(g)

    # ---- extract: nx_extract, each version the shaders come from, the DLC ----
    def extract(self):
        o, g = self.o, self.g
        picks = nsp.pick_nsps(self.fam, self.have, self.versions)
        ex = self.work / 'extract'; ex.mkdir(parents=True, exist_ok=True)
        # NSZ / XCZ: only what a missing version will read is decompressed.
        # A previous successful extraction takes no new full-game allocation.
        if getattr(self, 'program_selection', None):
            self.check_program_sources()
            fresh = lambda v: self.program_extraction_matches(ex / v, v)
        else:
            fresh = lambda v: (ex / v / 'ExeFS/main').exists() and (ex / v / 'RomFS' / g.get('romfs_marker')).exists() and (o.allow_damaged_media or not (ex / v / 'romfs_integrity_warnings.txt').exists()) and nsp.merged_selection_matches(ex / v, v, *picks[v])   # nsp.extract's reuse test
        missing = [v for v in self.versions if not fresh(v)]
        # A prior companion needs only its ExeFS and a streaming full-byte
        # comparison of RomFS, not a second physical extraction of that tree.
        full_missing = [v for v in missing if not (
            v == self.pkg_ver and getattr(self, 'previous_companion', None))]
        sources = {p for v in full_missing for p in picks[v] if p}
        additional = sum(dumps.size(p) * (2 if dumps.compressed(p) else 1) for p in sources)
        if missing and not full_missing:
            say('existing RomFS will be verified and reused in place; only ExeFS requires disk')
        if missing and nsp.free_gb(self.work) * (1 << 30) < additional + (256 << 20):
            raise BuildError(f'not enough space to extract missing version(s) {", ".join(missing)}: '
                             f'about {(additional + (256 << 20)) / 2**30:.1f} GiB needed; '
                             'already extracted versions remain available for reuse')
        zdlc = [p for _, _, p in self.fam['dlc'] if dumps.compressed(p)]
        # extract_aoc keys its reuse on the names, sizes and times of the NSPs it reads, decompressed ones here: with NSZ / XCZ DLC, porter keys it on those files instead
        dkey = nsp.fingerprint(sorted((t, p.name, p.stat().st_size, p.stat().st_mtime_ns) for t, _, p in self.fam['dlc']),
                               ('files', [NXNATIVE / 'dm/tools/nx_extract' / f for f in ('Program.cs', 'nx_extract.csproj')]))
        dkf = self.work / 'aoc.dumps.key'
        dlc_reused = bool(zdlc) and (self.work / 'aoc').is_dir() and nsp.reused(dkf, dkey) is not None
        m = self.unpack([p for v in self.versions if not fresh(v) for p in picks[v] if p] + ([] if dlc_reused else zdlc))
        picks = {v: tuple(m.get(p, p) if p else None for p in bu) for v, bu in picks.items()}
        PROG.stage('build nx_extract')
        needs_extraction = (not all(fresh(v) for v in self.versions) or
                            (bool(self.fam['dlc']) and not dlc_reused) or
                            bool(o.firmware and self.ap.sysdata))
        nx = None
        if needs_extraction:
            nx = getattr(self, 'update_extractor', None) or nsp.build_nx_extract(NXNATIVE, self.work, self.logs, self.env)
        PROG.end('skipped (existing extraction)' if nx is None else '')
        if nx is not None and getattr(self, 'previous_companion', None):
            for ver in self.versions:
                if ver == self.pkg_ver and not fresh(ver):
                    self.restore_companion_romfs(nx, ex, ver, *picks[ver])
        self.dirs = {}
        for ver in self.versions:
            direct = getattr(self, 'direct_romfs_pack', None) if ver == self.pkg_ver else None
            options = dict(allow_damaged_media=o.allow_damaged_media)
            if direct is not None:
                options['romfs_output'] = direct / 'RomFS'
            if getattr(self, 'program_selection', None):
                extracted = self.extract_selected_program(nx, ex, ver, *picks[ver])
            else:
                extracted = nsp.extract(nx, o.keys, ex, ver, *picks[ver], None, self.logs, g, **options)
            if direct is not None:
                if (not (extracted / 'RomFS' / g.get('romfs_marker')).is_file() or
                        not (extracted / 'RomFS').samefile(direct / 'RomFS')):
                    raise BuildError('direct companion RomFS extraction did not produce the expected tree')
                direct_romfs.finish(direct, self.direct_romfs_identity)
                say(f'RomFS extracted in its final companion location: {direct / "RomFS"}')
            self.dirs[ver] = extracted
        for d in self.dirs.values(): nsp.require_64bit(d / 'ExeFS', f'{g.get("name", g.id)} ({g.id})')
        bad = [] if self.derived else [f'{v}: {x}' for v in self.versions for x in nsp.build_mismatch(self.dirs[v], v, g)]
        if g.id == '01007EF00011E000' and self.pkg_ver == 'v786432' and not self.derived:
            if bad or o.allow_damaged_media:
                raise BuildError('BOTW 1.6.0 experimental registration requires all three exact module builds and strict media extraction')
        if bad and getattr(self, 'program_selection', None):
            raise BuildError(f'program build mismatch: {"; ".join(bad)}')
        if bad and self.o.game_update:
            raise BuildError(f'Game update executable inputs do not match the registered builds: {"; ".join(bad)}')
        if bad and self.provisional: raise BuildError(f'not the builds the provisional profile registers: {"; ".join(bad)}')
        if bad:
            self.derived = f'not the builds game profile {g.id} registers: {"; ".join(bad)}'
            say(f'{self.derived}: packing {self.pkg_ver} from a profile derived from it')
            self.versions, self.dirs = [self.pkg_ver], {self.pkg_ver: self.dirs[self.pkg_ver]}
        self.game = self.dirs[self.pkg_ver]
        nsp.rmtree(self.work / 'profile-mem')   # an earlier run's --alias-headroom copy (mem_profile)
        if self.derived:   # the derived profile (android.tsv included) goes into the build folder, and every tool takes it first
            pdir = self.work / 'profile-derived'   # not profile/: an experimental port's copy there is the profile it derives from
            disp = nsp.derive_profile(g, pdir / g.id, self.pkg_ver, self.game, g.words('modules'))
            # automatic headroom only for another build: a registered one, derived because the folder lacks a shader version, keeps the layout it was tested with
            other = self.pkg_ver not in g.builds() or bool(nsp.build_mismatch(self.game, self.pkg_ver, g))
            gb = self.o.alias_headroom if self.o.alias_headroom is not None else (ALIAS_HEADROOM >> 30 if other else 0)
            if grown := alias_headroom(pdir / g.id / 'game.tsv', gb):
                self.derived_mem = f'its alias region has {gb} GB of headroom over the tested build\'s (mem_alias {grown[0]:#x} → {grown[1]:#x}); {ALIAS_HINT}'
                say(f'derived game profile: {self.derived_mem}' + ('' if self.o.alias_headroom is None else ' (--alias-headroom)'))
            self.use_profile_dir(pdir, first=True)
            self.g = game.load(g.id); self.ap = android_profile.AndroidProfile(self.g)
            say(f'derived game profile for {self.pkg_ver} ({disp}): {self.g.dir}')
            self.lost = lost_patches(g.builds(), self.game / 'ExeFS', g.words('modules'))
            for x in self.lost:
                say(f'[RED] {x}: the port may fail where they are needed; register them for this build (dm/tools/nso_fnmap.py carries addresses over) or port a version the '
                    f'profile registers')
        else: self.mem_profile()
        if dlc_reused:
            PROG.stage('extract DLC'); self.aoc = self.work / 'aoc'; PROG.end(f'{len(self.fam["dlc"])} DLC, reused (inputs unchanged)')
        else:
            self.aoc = nsp.extract_aoc(nx, o.keys, NXNATIVE, self.work, self.app, dict(self.fam, dlc=[(t, v, m.get(p, p)) for t, v, p in self.fam['dlc']]), self.logs)
            if zdlc: dkf.write_text(f'{dkey}\n')
            else: nsp.rmtree(dkf)
        if o.game_update and o.game_update.old_dlc:
            from porter.update_content import merge_previous_aoc
            self.aoc = merge_previous_aoc(o.game_update, self.aoc, self.work / 'aoc-update')
        self.sysdata = self.extract_sysdata(nx)
        self.drop_unpacked()   # everything that reads them has run, and the shader stages that follow need the room
        self.base = next((self.dirs[v] for v in self.versions if picks[v][1] is None or v == 'v0'), self.dirs[self.versions[0]])
        self.app_name = o.app_name or nacp.name(self.base / 'control.nacp') or self.g.get('name', self.g.id)
        self.display = nacp.version(self.game / 'control.nacp') or nacp.version(self.base / 'control.nacp') or '1.0'
        if getattr(self, 'program_selection', None):
            self.app_name = o.app_name or self.g.get('name', self.g.id)
            self.display = self.g.builds()[self.pkg_ver]['display']
        lang_in = o.language or self.cfg.get('language')
        # The language the phone is set to is a wish, not a demand: the pack follows it when the game has it, and the
        # port never fails for it (a Chinese phone and a Chinese game: without this the pack fell back to the game's
        # first language, which is Korean in the Asian releases)
        have = nacp.languages(self.game / 'control.nacp') or nacp.languages(self.base / 'control.nacp')
        self.langs = have or ['en-US']
        self.lang, notes = pick_language(lang_in, o.language_preferred, have)
        for n in notes: say(n)
        say(f'app: {self.app_name} {self.display} ({self.package}), game language {self.lang}')

    def mem_profile(self):
        """The player's --alias-headroom on a version the profile was brought up on (or a provisional or experimental profile): a copy of the profile in
        <build folder>/profile-mem/ with the bigger guest block, which every tool takes first. patches.py stays in dm/games, where patch_nso.py finds it. extract() removes
        an earlier run's copy before it, so the build folder keeps none without the option"""
        pdir = self.work / 'profile-mem'
        if not self.o.alias_headroom: return
        d = pdir / self.g.id; shutil.copytree(self.g.dir, d, ignore=shutil.ignore_patterns('patches.py', '__pycache__'))
        grown = alias_headroom(d / 'game.tsv', self.o.alias_headroom)
        if not grown:
            nsp.rmtree(pdir); say(f'--alias-headroom {self.o.alias_headroom}: {self.g.get("name", self.g.id)} declares no virtual address memory (sys_resource): its layout stays as it is'); return
        self.use_profile_dir(pdir, first=True)
        self.g = game.load(self.g.id); self.ap = android_profile.AndroidProfile(self.g)
        say(f'alias region: mem_alias {grown[0]:#x} → {grown[1]:#x} (+{self.o.alias_headroom} GB, --alias-headroom): {self.g.dir}')

    # ---- NSZ / XCZ: decompressed for the stages that read the game files (porter.dumps) into <build folder>/tmp/dumps/, deleted once extracted ----
    def unpack(self, paths):
        """paths' NSZ / XCZ → NSP, in one stage (a file decompressed earlier in this run is kept); returns {path: the file to read}"""
        todo = [p for p in dict.fromkeys(paths) if dumps.compressed(p) and p not in self.unpacked]
        if todo:
            d = self.work / 'tmp/dumps'; d.mkdir(parents=True, exist_ok=True)
            sizes = {p: dumps.size(p) for p in todo}; total, n = sum(sizes.values()), [0]
            if nsp.free_gb(d) < total / 2**30 + 1: raise BuildError(f'decompressing {", ".join(p.name for p in todo)} needs {total / 2**30:.1f} GB on the volume of {d}, which has {nsp.free_gb(d):.1f} GB free')
            PROG.add(1); PROG.stage('decompress NSZ / XCZ', unit='B', total=total)
            def done(k): n[0] += k; PROG.set(done=n[0])
            for p in todo:
                say(f'decompressing {p.name} ({sizes[p] / 2**30:.2f} GB) → {d}')
                self.unpacked[p] = dumps.decompress(p, d / dumps.unpacked_name(p), done)
            PROG.end(f'{len(todo)} file{"s" if len(todo) > 1 else ""}, {nsp.amount(total, "B")}, NCAs checked against their SHA-256 (not in ticketless dumps, whose NCA headers were rewritten)')
        return {p: self.unpacked.get(p, p) for p in paths}

    def drop_unpacked(self):
        if getattr(self, 'work', None): nsp.rmtree(self.work / 'tmp/dumps')
        self.unpacked = {}

    def extract_sysdata(self, nx):
        """The profile's system data titles (android.tsv sysdata), each a RomFS from the player's firmware dump (--firmware) into <work>/sysdata/<title ID>, which the
        data pack carries and the host mounts (DM_SYSDATA, dm/host/hle_fs.c). Firmware content is never shipped with the tool: without a dump the host's stand-in is used
        (MiiModel: Mii heads that draw nothing), and the port says so. Returns the folder, or None"""
        ids = self.ap.sysdata
        out = self.work / 'sysdata'; nsp.rmtree(out)
        if not ids: return None
        need = ', '.join(f'{t:016x}' for t in ids)
        if not self.o.firmware:
            say(f'[RED] {sysdata_no_firmware(self.g.get("name", self.g.id), ids)}')
            return None
        PROG.stage('extract system data')
        for t in ids:
            nsp.run([nx, self.o.keys, '--sysdata', self.o.firmware, f'{t:016x}', out / f'{t:016x}'], self.logs / 'sysdata.log', env=self.env)
        PROG.end(f'{need} from {self.o.firmware}')
        return out

    def check_graphics(self):
        """What the Android host can run: NVN games whose shaders are all in their files. The other kinds need a step upstream runs on a Mac (booting the game in the Mac host)
        or a graphics layer the Android host does not have yet"""
        src = profile_guess.build_sources(self.game / 'ExeFS', self.game / 'RomFS', self.g.words('modules'))
        gfx = src['graphics'][0]
        # OpenGL ES: the device's own GL driver runs it (dm/android/gl_android.c); no shaders to translate, the game compiles its GLSL ES at run time
        self.gl = gfx == 'gl'
        if self.gl: say(f"{self.app_name} renders with OpenGL ({src['graphics'][1]}): the Android host hands its GL calls to the device's OpenGL ES driver"); return
        if gfx != 'nvn': raise BuildError(f'{self.app_name} renders with {gfx} ({src["graphics"][1]}): the Android host replays NVN or OpenGL ES only so far')
        self.glsl_capture_receipt = None
        if src['glslc_capture'][0]:
            self.check_cached_glslc()
        # Game Freak's GFPAKs and Trinity packs with Oodle entries: decoded by the game's own decoder on the Android device (device_oodle), or on this machine when the porter
        # runs on the phone app (local_oodle); PKZ packs still need the Mac host
        self.oodle_why = src['oodle_packs'][1] if src['oodle_packs'][0] and ('GFPAK' in src['oodle_packs'][1] or 'Trinity' in src['oodle_packs'][1]) else ''
        # Unreal paks (version 11) and IoStore containers: their shader code archives are decoded with the game's own Oodle too (device_ue)
        self.ue_why = src['ue_decode'][1] if src['ue_decode'][0] else ''
        inline = src.get('ue_inline', (False, ''))
        self.ue_inline_why = inline[1] if inline[0] else ''
        # The native host already implements LZ5 after SDK startup. Admit only
        # proven LZ5 legacy packs, not arbitrary legacy or unreadable archives.
        self.ue_lz5 = bool(src.get('ue_lz5', (False, ''))[0] and src['ue_legacy'][0])
        if self.ue_lz5:
            self.ue_inline_why = '; '.join(x for x in (self.ue_inline_why, src['ue_lz5'][1]) if x)
            if self.oodle_why or self.ue_why or inline[0]:
                raise BuildError(f'{self.app_name}: mixed LZ5 and other decoder workloads are not supported by the single-decoder host')
        if self.ue_inline_why and not on_android():
            raise BuildError(f"{self.app_name}: inline Unreal shader decoding currently requires the on-device Android porter; a remote ADB streaming decoder is not supported")
        # Upstream #480: a matching on-disk Unreal shader decode stamp makes
        # repeated FFRS exports independent of another Oodle decoder launch.
        # Preflight also runs in minimal/survey contexts without extracted versions yet.
        ue_cached = bool(self.ue_why) and bool(getattr(self, 'versions', ())) and all(
            (self.dirs[v] / 'ue_shaders/stamp').is_file() and
            (self.dirs[v] / 'ue_shaders/stamp').read_text() == nsp.ue_stamp(self.dirs[v]) for v in self.versions)
        why = self.oodle_why or ('' if ue_cached else self.ue_why)
        # The game's own decoder runs the game's own code (it boots the game's modules): the patches the profile registers for the tested build are needed there, and the rewriter applies
        # them by build ID only. A dump of another build runs without them and the decoder crashes in the game's initialization, so the port stops here, before it starts.
        if (self.oodle_why or self.ue_why or self.ue_inline_why) and self.lost:
            vers = ', '.join(b.get('display', v) for v, b in self.g.builds().items() if 'main' in b)
            raise BuildError(f"{self.app_name}: this dump is not the build the game profile registers, and the game's own decoder (its shaders are Oodle-compressed) needs the patches of "
                             f"the tested build: {'; '.join(self.lost)}. Port the version the profile registers ({vers}), or register the patches for this build "
                             f"(dm/tools/nso_fnmap.py carries the addresses over)")
        self.oodle_run, self.oodle_local, self.oodle_where = None, False, ''
        if why:
            where = oodle_where(self.tools)
            if where == 'local':   # the phone app's porter IS the device: the game's own decoder runs here, with no adb and no second device
                self.oodle_local, self.oodle_where = True, 'here'
            elif where == 'device':
                try: Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say).pick()
                except (AdbError, KeyError) as e: raise BuildError(f"{self.app_name}'s shaders are in Oodle-compressed archives ({why}): the port decodes them with the game's own decoder on "
                                                                   f'the Android device, so connect it (adb) and port again ({e})') from e
                self.oodle_where = 'on the device'
            else:
                raise BuildError(f"{self.app_name}'s shaders are in Oodle-compressed archives ({why}): the port decodes them with the game's own decoder on the Android "
                                 f'device, so it needs adb and the device even without installing. {NO_ADB}; then connect the device (USB debugging on) and port again')
            # The split needs the game's own decoder only for the Oodle entries of GFPAK / Trinity packs. A pure Unreal game's shader code archives are decoded by device_ue (its own
            # rounds), so the split gets no decoder: it would boot the game for a job of zero entries (and crash on a dump whose build the profile does not register).
            self.oodle_run = self.device_oodle if self.oodle_why else None
        for k in (() if self.ue_lz5 else ('ue_legacy',)) + (() if self.ue_why else ('ue_decode',)) + (() if self.oodle_why else ('oodle_packs',)):
            if src[k][0]: raise BuildError(f'{self.app_name} needs a step that boots the game in the Mac host ({src[k][1]}), which the Android port cannot run yet')

    def check_cached_glslc(self):
        """Reuse only an exact, already supplied single-build capture set; never boot a guest."""
        if (getattr(self, 'provisional', False) or getattr(self, 'derived', '') or
                not getattr(self, 'pkg_ver', None) or self.versions != [self.pkg_ver]):
            raise BuildError(f'{self.app_name}: offline GLSLC capture reuse requires one exact registered build')
        builds = self.g.builds().get(self.pkg_ver, {})
        if not set(self.g.words('modules')) <= set(builds) or nsp.build_mismatch(self.game, self.pkg_ver, self.g):
            raise BuildError(f'{self.app_name}: GLSLC captures cannot be reused for a different executable build')
        directory = self.game / 'glslc_capture'
        try:
            self.glsl_capture_receipt = glslc_inputs.verify(directory, nsp.glslc_wanted(self.g))
        except (OSError, ValueError) as exc:
            raise BuildError(f'{self.app_name}: supply the exact GLSLC captures from your own game in {directory}: {exc}; automatic capture is not implemented') from exc
        say(f'reusing {len(self.glsl_capture_receipt)} verified offline GLSLC captures')

    # ---- the game's own Oodle decoder, for the shader split (Pokémon Legends: Arceus's GFPAKs, Pokémon Legends: Z-A's Trinity packs) ----
    ODEV = '/data/local/tmp/nx2a-oodle'   # dmhost, the rewritten modules and the job, removed afterwards
    def oodle_host(self):
        """The host built as a tool (build.py --exe): the game's own modules and the game's own OodleLZ_Decompress, run without a window. It lands in the host stage's own
        folder, so its objects serve both → the executable"""
        out = self.aw / ('host-debug' if self.o.debug else 'host')   # the host stage's own folder: its objects serve both
        PROG.set(step="building the host as a tool for the game's Oodle decoder")
        nsp.run([PY, DM / 'android/build.py', '--game', self.g.id, '--ndk', self.tools['ndk'], '--out', out, '--exe', '--jobs', str(self.o.jobs)] + ([] if self.o.debug else ['--release'])
                + (['--no-lsfg'] if self.o.no_lsfg else []),
                self.logs / 'android_oodle_host.log', env=self.env)
        return out / 'dmhost'
    def device_oodle(self):
        """The game's own Oodle decoder decodes the Oodle entries of the GFPAKs and of the Trinity packs (Pokémon Legends: Arceus, Pokémon Legends: Z-A): on the Android device
        (adb), or on this machine when the porter runs on the phone app (the device is this machine). Every entry goes in one job file (1.6 GB for Pokémon Legends: Arceus,
        4.4 GB for Pokémon Legends: Z-A's 223,018 files), decoded in one run; only the entries that hold a BNSH shader come back (DM_OODLE_JOB_BNSH), written as the split's
        decoded folder (shader_split.py gfpak_decoded, trpfs_decoded). Streaming the entries through an adb forward instead reset the connection whenever both directions
        were busy.
        → the split's environment"""
        PROG.set(step="the game's Oodle entries in a job file")
        where = getattr(self, 'oodle_where', '') or 'on the device'
        tmp = self.work / 'tmp/oodle'; nsp.rmtree(tmp); tmp.mkdir(parents=True)
        recs, job = oodle_job([self.dirs[v] / 'RomFS' for v in self.versions], tmp)
        PROG.set(step=f"the game's Oodle decoder {where}: {len(recs):,} entries, {job.stat().st_size / 2**30:.1f} GB")
        self.oodle_job(job, tmp / 'job.out', bnsh=True)
        return {'DM_GFPAK_DECODED': str(oodle_result(tmp, recs, self.oodle_why, where))}
    def device_ue_inline(self):
        """Use one local decoder for inline UE package and shader streams, bounded to one split worker."""
        env = self.device_oodle() if getattr(self, 'oodle_why', '') else {}
        dmhost = getattr(self, 'oodle_host_path', None)
        if not dmhost:
            dmhost = self.oodle_host(); self.oodle_host_path = dmhost
        os.chmod(dmhost, 0o755)
        if getattr(self, 'ue_lz5', False):
            # Late SDK startup may mount game storage. Never touch a player's save.
            scratch = self.work / 'tmp/lz5-host'
            nsp.rmtree(scratch)
            for folder in ('save', 'temp'): (scratch / folder).mkdir(parents=True, exist_ok=True)
            env.update(DM_ROMFS=str(self.game / 'RomFS'), DM_SAVE=str(scratch / 'save'),
                       DM_TEMP=str(scratch / 'temp'))
        return dict(env, DM_OODLE_HOST=str(dmhost), DM_OODLE_MODULES=str(self.patched),
                    DM_OODLE_ANDROID='1', J='1')

    def oodle_job(self, job, out, bnsh=False):
        """One Oodle job file (hle_oodle.c: "DMOJ" records) decoded into out ("DMOR"); the job file is removed. On the device the host runs as an executable and the rewritten
        modules go there once a port (device_oodle_end removes them); here it runs on this machine (the phone app's porter IS the device).
        bnsh: only the entries that hold a BNSH shader come back (DM_OODLE_JOB_BNSH)"""
        if getattr(self, 'oodle_local', False): return self.local_oodle_job(job, out, bnsh)
        return self.device_oodle_job(job, out, bnsh)
    def device_oodle_job(self, job, out, bnsh=False):
        """The job, decoded on the device: the host as an executable and the rewritten modules go to the device once a port (device_oodle_end removes them)"""
        adb = getattr(self, 'oodle_adb', None)
        if not adb:
            adb = Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say); adb.pick()
            host = self.aw / ('host-debug' if self.o.debug else 'host')   # the host stage's own folder: its objects serve both
            PROG.set(step="building the host as a tool for the game's Oodle decoder")
            nsp.run([PY, DM / 'android/build.py', '--game', self.g.id, '--ndk', self.tools['ndk'], '--out', host, '--exe', '--jobs', str(self.o.jobs)] + ([] if self.o.debug else ['--release']),
                    self.logs / 'android_oodle_host.log', env=self.env)
            adb.shell(f'rm -rf {self.ODEV}; mkdir -p {self.ODEV}/mods', check=False)
            adb.push_file(host / 'dmhost', f'{self.ODEV}/dmhost'); adb.push_tree(self.patched, f'{self.ODEV}/mods')
            self.oodle_adb = adb
        adb.push_file(job, f'{self.ODEV}/job.bin'); nsp.rmtree(job)
        # (the device's timeout ends the decoder before adb gives up, so no decoder is left running and holding memory on the device)
        r = adb.shell(f'chmod 755 {self.ODEV}/dmhost; cd {self.ODEV} && rm -f job.bin.out && DM_OODLE_JOB={self.ODEV}/job.bin{" DM_OODLE_JOB_BNSH=1" if bnsh else ""} timeout 3300 ./dmhost mods '
                      f'> job.log 2>&1; echo "exit $?"; grep -a -e DM_OODLE_JOB -e RED job.log | tail -5', timeout=3600)
        (self.logs / 'android_oodle_job.log').write_text(r, encoding='utf-8')
        if 'exit 0' not in r: raise BuildError(f"the game's Oodle decoder on the device failed (see {self.logs / 'android_oodle_job.log'})")
        adb.run('pull', f'{self.ODEV}/job.bin.out', str(out), timeout=1800)
        adb.shell(f'rm -f {self.ODEV}/job.bin {self.ODEV}/job.bin.out', check=False)
    def local_oodle_job(self, job, out, bnsh=False):
        """The same job, decoded here: the phone app's porter IS the device (Android, arm64), so the game's own code runs on this machine — no adb, no second device. The host
        built as an executable (build.py --exe) takes the job file and the rewritten modules, decodes with the game's own OodleLZ_Decompress (the same ARM64 code the Switch
        runs) and writes the answer beside the job file → out"""
        dmhost = getattr(self, 'oodle_host_path', None)
        if not dmhost:
            dmhost = self.oodle_host(); self.oodle_host_path = dmhost
        os.chmod(dmhost, 0o755)   # a file the App unpacked is not executable: the phone's own exec bit
        env = dict(self.env, DM_OODLE_JOB=str(job))
        if bnsh: env['DM_OODLE_JOB_BNSH'] = '1'
        env.pop('LD_LIBRARY_PATH', None)   # the guest's glibc libraries are none of the bionic host's business: its own are in /system/lib64
        try:
            r = subprocess.run([str(dmhost), str(self.patched)], env=env, capture_output=True, text=True, errors='replace', timeout=3600)
        except subprocess.TimeoutExpired:
            raise BuildError(f"the game's Oodle decoder took more than an hour and was stopped (see {self.logs / 'android_oodle_job.log'})")
        (self.logs / 'android_oodle_job.log').write_text((r.stdout or '') + (r.stderr or ''), encoding='utf-8')
        if r.returncode != 0: raise BuildError(f"the game's Oodle decoder failed (see {self.logs / 'android_oodle_job.log'})")
        answer = job.with_name(job.name + '.out')   # the host writes the answer beside the job file
        if not answer.is_file(): raise BuildError(f"the game's Oodle decoder wrote no answer (see {self.logs / 'android_oodle_job.log'})")
        shutil.move(str(answer), str(out))
        nsp.rmtree(job)   # the job file is up to 4.4 GB: the phone has no room to keep it

    # ---- Unreal Engine shader code archives decoded with the game's own Oodle (the Mac does it in decode_ue_shaders) ----
    UE_ROUNDS = 4
    def device_ue(self):
        """Unreal Engine keeps its shaders in shader code archives that only the game's own Oodle decodes: in its paks (version 11; each shader Oodle-compressed, Octopath Traveler 0), or
        in IoStore containers (Unreal Engine 5.6, FINAL FANTASY RESONANCE: shader libraries whose shader groups are Oodle-compressed as wholes, 5,919 groups in 64 KB container blocks
        that are stored). uepak.job reads both through a decoder it calls one stream at a time; on the Mac that is the host over a pipe (OodleHost), which adb cannot carry (its stdin is
        not binary-safe on Windows, and a forward reset when both directions were busy). Here it runs in rounds instead: uepak.job runs with a decoder that answers from the
        streams decoded so far and notes the others (answering zeros, so a stream that depends on one noted is noted only in a later round, with its real bytes, and a read that
        fails on the zeros ends the round); the noted ones go to the device as one job (oodle_job), and the next round runs. A round that notes nothing has decoded everything;
        its per-shader Oodle job (paks) goes to the device as well, and the decoded archives land in <version dir>/ue_shaders, where the split reads them, with the NSP script's stamp.
        The streams a round decoded are written to <version dir>/ue_streams/<the paks' digest>, one file each, so a run that stops (the phone's memory, the app killed) continues with
        the streams it has and asks the decoder for the rest only"""
        import hashlib
        import struct
        todo = {v: self.dirs[v] for v in self.versions if not ((self.dirs[v] / 'ue_shaders/stamp').exists() and (self.dirs[v] / 'ue_shaders/stamp').read_text() == nsp.ue_stamp(self.dirs[v]))}
        if not todo: return
        PROG.add(1); PROG.stage('UE shader decode', step='the shader code archives')
        tmp = self.work / 'tmp/ue'; tmp.mkdir(parents=True, exist_ok=True); total = 0
        for v, d in todo.items():
            jd = tmp / f'job_{v}'
            sdir = d / 'ue_streams' / hashlib.sha1(nsp.ue_stamp(d).encode()).hexdigest()[:16]   # the streams decoded so far, on disk
            sdir.mkdir(parents=True, exist_ok=True)
            for old in (d / 'ue_streams').iterdir():
                if old != sdir: nsp.rmtree(old)   # another pak set's streams are of no use
            for rnd in range(self.UE_ROUNDS):
                # FFR's thousands of IoStore streams previously duplicated hundreds
                # of MB: compressed inputs plus the entire decoded DMOR result.
                pending_dir = tmp / 'pending'
                nsp.rmtree(pending_dir); pending_dir.mkdir(parents=True)
                want = {}
                def dec(comp, n):
                    k = (hashlib.sha1(comp).digest(), n)
                    name = f'{k[0].hex()}-{k[1]}'
                    f = sdir / name
                    if f.is_file():
                        b = f.read_bytes()
                        if len(b) == n: return b
                    if k not in want:
                        src = pending_dir / name
                        src.write_bytes(comp)
                        want[k] = src
                    return bytes(n)
                nsp.rmtree(jd); PROG.set(step=f'{v}: the shader code archives (round {rnd + 1})')
                try: listing, n = uepak.job(str(d / 'RomFS'), str(d / 'ExeFS/main'), str(jd), decode=dec)
                except (ValueError, struct.error, IndexError) as e:
                    if not want: raise BuildError(f'{v}: the Unreal shader code archives do not read: {e}') from e
                if not want:
                    nsp.rmtree(pending_dir)
                    break

                # Bound the resident decoder result to ~64 MiB per child process,
                # regardless of the number of groups in the game.
                batches, group, raw_sum = [], [], 0
                for k, src in want.items():
                    if group and (raw_sum + k[1] > (64 << 20) or len(group) >= 1024):
                        batches.append(group); group, raw_sum = [], 0
                    group.append((k, src)); raw_sum += k[1]
                if group: batches.append(group)
                PROG.set(step=f"{v}: {len(want):,} Oodle streams in {len(batches)} bounded batch(es) {self.oodle_where} (round {rnd + 1})")
                got = 0
                for bi, group in enumerate(batches, 1):
                    job, out = tmp / 'round.job', tmp / 'round.out'
                    nsp.rmtree(job); nsp.rmtree(out)
                    with job.open('wb') as f:
                        f.write(b'DMOJ' + struct.pack('<I', len(group)))
                        for (_, raw), src in group:
                            f.write(struct.pack('<II', src.stat().st_size, raw))
                            with src.open('rb') as inp: shutil.copyfileobj(inp, f, 1 << 20)
                    PROG.set(step=f'{v}: Oodle batch {bi}/{len(batches)} (round {rnd + 1})')
                    self.oodle_job(job, out)
                    with out.open('rb') as inp:
                        hdr = inp.read(8)
                        if len(hdr) != 8 or struct.unpack('<II', hdr) != (0x524f4d44, len(group)):
                            raise BuildError("the game's Oodle decoder answered for other streams than it was given")
                        for k, _ in group:
                            size = inp.read(4)
                            if len(size) != 4: raise BuildError("the game's Oodle decoder returned a truncated record header")
                            ln = struct.unpack('<I', size)[0]
                            if ln in (0, 0xffffffff): continue
                            if ln != k[1]:
                                raise BuildError(f"the game's Oodle decoder returned {ln} bytes, expected {k[1]}")
                            name = f'{k[0].hex()}-{k[1]}'
                            partial = sdir / (name + '.partial')
                            with partial.open('wb') as dst:
                                left = ln
                                while left:
                                    chunk = inp.read(min(left, 1 << 20))
                                    if not chunk: raise BuildError("the game's Oodle decoder returned a truncated record")
                                    dst.write(chunk); left -= len(chunk)
                            partial.replace(sdir / name)
                            got += 1
                        if inp.read(1): raise BuildError("the game's Oodle decoder returned trailing unexpected data")
                    nsp.rmtree(out)
                nsp.rmtree(pending_dir)
                say(f'{v}: round {rnd + 1}: {got:,} of {len(want):,} Oodle streams decoded {self.oodle_where}')
                if not got: raise BuildError(f"{v}: the game's Oodle decoder decoded none of {len(want):,} streams (see {self.logs / 'android_oodle_job.log'})")
            else: raise BuildError(f'{v}: the Unreal shader code archives still need Oodle streams after {self.UE_ROUNDS} rounds')
            if not listing: raise BuildError(f'the RomFS has Unreal paks, but none under {d / "RomFS"} holds a shader code archive: where the shaders are has to be found first')
            if n:   # Oodle-compressed shaders in the paks' archives (Octopath Traveler 0): uepak.job's own job file
                PROG.set(step=f"{v}: {n:,} shaders with the game's decoder {self.oodle_where}")
                self.oodle_job(jd / 'oodle.job', jd / 'oodle.job.out')   # (finish reads job.json and the output only)
            out = d / 'ue_shaders.partial'; nsp.rmtree(out)
            uepak.finish(str(jd), str(out)); (out / 'stamp').write_text(nsp.ue_stamp(d))
            nsp.swap_in(out, d / 'ue_shaders'); nsp.rmtree(jd)
            nsp.rmtree(d / 'ue_streams')   # the decode is done: the streams on disk are of no use
            say(f'{v}: ' + '; '.join(f'{x["name"]} {x["shaders"]:,} shaders' + (f' ({x["compression"]})' if x.get('compression') else '') for x in listing))
            total += n + sum(x['shaders'] for x in listing if x['compression'] == 'IoStore, decoded')
        nsp.rmtree(tmp)
        PROG.end(f'{total:,} shaders decoded {self.oodle_where}')
    def device_oodle_end(self):
        adb = getattr(self, 'oodle_adb', None)
        if adb:
            self.oodle_adb = None
            try: adb.shell(f'rm -rf {self.ODEV}', check=False)
            except AdbError as e: say(f'the Oodle decoder left on the device ({e}): {self.ODEV}')
        if getattr(self, 'oodle_local', False): nsp.rmtree(self.work / 'tmp/oodle')

    # ---- 60 fps (--fps60): the profile's own cap (fps_target: frame-step stubs or hle_fpslock.c's rows), else the community's FPSLocker config of the build ----
    def fps_unlock(self):
        self.fps_env, self.fps_files = [], {}
        self.env.pop('DM_PATCHES_EXTRA', None)
        if not self.o.fps60: return
        PROG.stage('60 fps', step='the game profile')
        if self.g.get('fps_ceiling', '0') != '0':   # a game that runs at 60 on the Switch, held at 30 by default: the ceiling lifted (android/gfx_vk_present.c dm_fps_ceiling)
            self.fps_env = ['DM_FPS_CEILING=0', 'DM_ADAPTIVE_FPS=0']; PROG.end('the game profile\'s 30 fps ceiling lifted (fps_ceiling), adaptive downshift disabled'); return
        if self.g.get('fps_target', '0') != '0':
            self.fps_env = ['DM_FPS_TARGET=60', 'DM_ADAPTIVE_FPS=0']
            # Unreal's rhi.SyncInterval may already have been applied to an
            # NVN window before the host patches the game-thread cvar. Avoid
            # keeping the Switch's two-vsync hold at 30 on a 60-fps export.
            # This is safe for FFRS, whose simulation uses elapsed time; it
            # is not a blanket display-interval override for other games.
            if self.g.id.upper() == '0100606026F12000':
                self.fps_env.append('DM_PRESENT_INTERVAL=display')
            PROG.end('the game profile frame-rate cap at 60; automatic 40/30 downshifts disabled')
            return
        img, bid = fpslocker.nso_image(self.game / 'ExeFS/main')
        src = fpslocker.url(self.g.id, bid); d = self.aw / 'fpslock'; d.mkdir(exist_ok=True); cache = d / f'{bid[:16].upper()}.yaml'
        PROG.set(step='fetching the FPSLocker-Warehouse config')
        try: text = fpslocker.fetch(self.g.id, bid)
        except OSError as e:
            if not cache.is_file(): say(f'[RED] 60 fps: {src} could not be fetched ({e}): no FPSLocker config applied; built-in profile patches are unaffected'); PROG.end('external config not fetched; built-in patches unaffected'); return
            text = cache.read_text(encoding='utf-8'); say(f'[RED] 60 fps: {src} could not be fetched ({e}): using the copy fetched before')
        if text is None:
            nsp.rmtree(cache); say(f'60 fps: FPSLocker-Warehouse has no config for main build {bid[:16].upper()}: no FPSLocker config applied; built-in profile patches are unaffected'); PROG.end('no external config for this build; built-in patches unaffected'); return
        cache.write_text(text, encoding='utf-8')
        try: tsv, cuts = fpslocker.convert(text, img, bid, src)
        except fpslocker.Refused as e: say(f'[RED] 60 fps: {src} cannot be applied ({e}): no FPSLocker config applied; built-in profile patches are unaffected'); PROG.end('external config not applicable; built-in patches unaffected'); return
        (d / 'fpslock.tsv').write_text(tsv, encoding='utf-8', newline='\n')
        if cuts:   # code bytes: the rewriter's cuts, applied before it rewrites main (patch_nso.py DM_PATCHES_EXTRA; part of the rewrite's reuse key)
            (d / 'patches.py').write_text(fpslocker.patches_py(bid, cuts, src), encoding='utf-8', newline='\n'); self.env['DM_PATCHES_EXTRA'] = str(d / 'patches.py')
        # FPSLocker paces the presents for its target itself, whatever interval the game asks for, so its configs leave the game's interval alone: presents follow the display (present_interval display)
        self.fps_env = ['DM_FPS_TARGET=60', 'DM_ADAPTIVE_FPS=0', f'DM_FPS_LOCKS={datapack.files_folder(self.package)}/fpslock.tsv', 'DM_PRESENT_INTERVAL=display']
        self.fps_files = {'fpslock.tsv': d / 'fpslock.tsv'}
        n = tsv.count('\n') - 3
        say(f'60 fps: FPSLocker-Warehouse config {src}, by masagrator and contributors: {n} memory write(s)' + (f', {len(cuts)} code cut(s)' if cuts else ''))
        PROG.end(f'{n} memory write(s)' + (f', {len(cuts)} code cut(s)' if cuts else ''))

    def refresh_worker_budget(self):
        # Re-evaluate each new stage against the original request. The current
        # cap protects this stage and does not permanently limit later stages.
        requested = getattr(self, 'requested_jobs', self.o.jobs)
        self.o.jobs = resources.safe_jobs(requested)
        self.env['J'] = str(self.o.jobs)

    # ---- rewrite: patch_nso.py for the Android host's thread slots ----
    def rewrite(self):
        self.patched = self.aw / f'patched_{self.pkg_ver}'   # beside, not over, an iOS build's patched_<version>: the rewrite's reuse key does not include the target
        if resources.is_android():
            # patch_nso.py is launched by the shared NSP rewriter, not by the shader worker pool.
            # Re-check after extraction: the phone may have less free RAM than at build start.
            self.refresh_worker_budget()
            self.env['DM_REWRITE_JOBS'] = str(self.o.jobs)
            say(f'Android rewrite: at most {self.o.jobs} concurrent module(s)')
        rewrite_env = dict(self.env, DM_TARGET='android')
        # BOTW 1.6.0's guest spin locks need acquire ordering on modern ARM.
        # Generate a title/build-scoped, byte-guarded extra patch before the
        # shared rewriter copies exclusive windows. The generated bytes are
        # included in its existing rewrite key; no global receipt changes.
        from porter import botw_lock
        if self.g.id == botw_lock.TITLE and self.pkg_ver == 'v786432':
            main = self.game / 'ExeFS/main'
            if nsp.build_id(main) == botw_lock.BUILD:
                extra = self.aw / 'botw-1.6-lock-cuts.py'
                try:
                    count = botw_lock.prepare_patch(main, extra, DM / 'tools')
                except (ValueError, OSError, AssertionError) as exc:
                    raise BuildError(f'BOTW 1.6.0 acquire-ordering verification failed: {exc}') from exc
                if not count:
                    raise BuildError('BOTW 1.6.0 acquire-ordering verification produced no cuts')
                rewrite_env['DM_PATCHES_EXTRA'] = os.pathsep.join(filter(None, (rewrite_env.get('DM_PATCHES_EXTRA'), str(extra))))
                say(f'BOTW 1.6.0: {count} verified lock acquire ordering corrections')
        nsp.rewrite(PY, NXNATIVE, self.game / 'ExeFS', self.patched, rewrite_env, self.logs, self.g)
        if self.derived or self.provisional:   # the keys that need the rewritten modules (upstream's provisional steps)
            nsp.provisional_prep(PY, NXNATIVE, self.env, self.logs, self.g)
            self.g = nsp.refine_after_rewrite(self.g, self.game, self.patched)
            if self.provisional and profile_guess.heap_check_needed(self.game / 'ExeFS') and not nsp.heap_checked(self.g):
                say('[RED] no heap check: it boots the game in the Mac host; the provisional profile keeps its guessed heap keys')

    # ---- shaders: upstream's split, then SPIR-V for the Vulkan backend ----
    def shaders(self):
        # A registered alternate can have different shaders without changing the
        # shared native profile. Generate its tables in the build directory only.
        registered_variant = not self.derived and not self.provisional and any(
            row and row[0] == self.pkg_ver for row in self.g.values('version_shaders'))
        reconcile = not self.derived and not self.provisional and any(
            row == [self.pkg_ver] for row in self.g.values('shader_map_reconcile'))
        extension = bool(self.o.game_update and self.o.game_update.dlc)
        if not registered_variant and not reconcile and not extension:
            return self.build_shaders()
        original, original_env = self.g, self.env
        parent = self.work / 'shader-profiles' / self.pkg_ver
        folder = parent / original.id
        nsp.rmtree(folder)
        folder.mkdir(parents=True, exist_ok=True)
        for source in original.dir.iterdir():
            if source.is_file() and (source.name == 'game.tsv' or source.name not in nsp.DERIVED_SKIP):
                shutil.copyfile(source, folder / source.name)
        try:
            self.g = game.Game(folder)
            self.env = dict(original_env, DM_GAMES_DIR=str(parent), DM_GAMES_FIRST='1')
            if original.id == '01007EF00011E000' and self.pkg_ver == 'v786432' and registered_variant:
                from porter import botw_shader_evidence as evidence
                if self.versions != [evidence.VERSION] or nsp.build_mismatch(self.game, self.pkg_ver, original):
                    raise BuildError('BOTW 1.6.0 requires exact registered executable identities and only its own update')
                def validate(folder):
                    try:
                        count = evidence.verify(original.dir, original.dir / 'evidence/v786432-union', folder)
                    except (OSError, ValueError) as exc:
                        raise BuildError(f'BOTW 1.6.0 shader evidence mismatch: {exc}') from exc
                    say(f'BOTW 1.6.0: {count:,} full-scan shader keys and union evidence verified')
                return self.build_shaders(local_tables=True, validate_tables=validate)
            if extension and (reconcile or not registered_variant):
                return self.build_shaders(local_tables=True, reference=original, allow_additions=True)
            if reconcile:
                return self.build_shaders(local_tables=True, reference=original)
            return self.build_shaders(local_tables=True)
        finally:
            self.g, self.env = original, original_env

    def build_shaders(self, local_tables=False, reference=None, allow_additions=False, validate_tables=None):
        self.temporal_shaders = None
        if getattr(self, 'gl', False):   # an OpenGL ES game: the driver compiles its shaders on the device
            self.dmsv = None
            for st in ('shader split', 'Vulkan shaders'): PROG.stage(st); PROG.end('none: the game renders with OpenGL ES')
            return
        previous_jobs = self.o.jobs
        self.refresh_worker_budget()
        if self.o.jobs != previous_jobs: say(f'shader split: {self.o.jobs} worker(s) after memory recheck')
        sv = self.versions
        pkg = self.work / 'shader' / 'pkg'
        try:
            if getattr(self, "ue_why", ""): self.device_ue()   # Unreal's shader code archives, decoded with the game's own Oodle (on the device, or here on the phone app) into <version dir>/ue_shaders before the split reads them
            # The splitter's cache key fingerprints the capture folder beside each
            # RomFS, not an arbitrary inherited DM_GLSLC_CAPTURE override.
            split_env = dict(self.env)
            split_env.pop('DM_GLSLC_CAPTURE', None)
            # Version/profile checks and exact-table fallback live in split_shaders.
            split_env.setdefault('DM_SPLIT_TARGETED', '1')
            nsp.split_shaders(PY, NXNATIVE, [self.dirs[v] / 'RomFS' for v in sv], [self.dirs[v] / 'ExeFS/main' for v in sv], pkg, split_env, self.logs, self.g, bool(self.derived or self.provisional or local_tables),
                               oodle=self.device_ue_inline if getattr(self, 'ue_inline_why', '') else getattr(self, 'oodle_run', None),   # inline UE uses one local streaming decoder
                               aoc=self.aoc, reference=reference, **({'allow_additions': True} if allow_additions else {}),
                               **({'validate_tables': validate_tables} if validate_tables is not None else {}))   # DLC with shaders of its own (Xenoblade Chronicles 3's archives)
        finally: self.device_oodle_end()
        receipt = getattr(self, 'glsl_capture_receipt', None)
        if receipt is not None:
            try:
                if glslc_inputs.verify(self.game / 'glslc_capture', {row[0] for row in receipt}) != receipt:
                    raise ValueError('capture content changed')
            except (OSError, ValueError) as exc:
                nsp.rmtree(pkg.with_name(pkg.name + '.key'))
                raise BuildError(f'GLSLC capture inputs changed during split: {exc}; port again') from exc
        self.dmsv = self.aw / 'shaders.dmsv'; kf = self.aw / 'shaders.dmsv.key'; cap = self.aw / 'captured_shaders'
        PROG.stage('Vulkan shaders', step='building the translator')
        xlate, xkey = self.translator()
        PROG.set(step='checking the inputs')
        def input_key(translator_key):
            # The translator's own inputs, found by following its imports (the bundle's readers are none of
            # them): a change to the split's readers must not cost a port the whole translation again.
            # The three helpers the export runs are named as well, so the key follows the tree this build
            # reads from (a checkout of another tree is a change of the tree).
            helpers = [DM / 'android/tools' / name for name in ('shader_vk.py', 'dmsv.py', 'shader_products.py')]
            return nsp.fingerprint(nsp.package_key(pkg), ('files', nsp.vulkan_files(NXNATIVE) + helpers),
                                   ('files', nsp.profile_files(self.g)), translator_key, product_cache.inventory(Path(xlate).parent),
                                   ('files', sorted(cap.glob('*.bin'))))
        key = input_key(xkey)
        published_report = Path(str(self.dmsv) + '.report.json')
        previous = getattr(self, 'prebuilt_translator_previous_key', None)
        legacy_key = (lambda: input_key(previous)) if previous else None
        if (note := product_cache.reused(kf, key, self.dmsv, companions=(published_report,),
                                         legacy_key=legacy_key)) is not None:
            self.index_temporal_shaders(kf)
            PROG.end(f'{note}, reused (inputs unchanged)'); return
        # Both translator and DMSV staging belong to this invocation. Once
        # nsp.run has reaped its process group, failure/cancellation can remove
        # this entire private scratch tree without touching published products.
        with tempfile.TemporaryDirectory(prefix='shader-run-', dir=self.aw) as shader_work:
            tmp = Path(shader_work) / 'shaders.dmsv.partial'
            report = Path(str(tmp) + '.report.json')
            def line(s):
                if m := re.match(r'(translating|compressing) (\d+) shaders', s): PROG.set(step=f'{m.group(1)} {int(m.group(2)):,} shaders')   # compressing: the bundle's SPIR-V (dmsv.py)
                elif s.startswith('Vulkan translation: '): PROG.set(step=s)
                elif s.startswith('[RED] '): say(s)
            # Upstream rechecks memory at translation start; retain our stricter governor.
            self.refresh_worker_budget()
            say(f'shader translation: {self.o.jobs} worker(s) after memory recheck')
            command = [PY, DM / 'android/tools/shader_vk.py', pkg, tmp, '--jobs', str(self.o.jobs),
                       '--dotnet', self.tools['dotnet'], '--xlate', xlate, '--capture', cap, '--report', report]
            if resources.is_android():
                command.extend(['--batch-size', '512'])
            say(f'shader translation storage: {shutil.disk_usage(self.aw).free / 2**30:.2f} GiB free before translation')
            nsp.run(command, self.logs / 'android_shaders.log', env=dict(self.env, WORK=shader_work), on_line=line)
            say(f'shader translation storage: {shutil.disk_usage(self.aw).free / 2**30:.2f} GiB free after translation')
            import shader_products
            try:
                count, expected, complete = shader_products.check_bundle(tmp, json.loads(report.read_text(encoding='utf-8')))
                if input_key(xkey) != key: raise ValueError('shader inputs changed during export; port again')
            except (OSError, ValueError, TypeError, KeyError) as e:
                raise BuildError(f'invalid shader export: {e} (see {self.logs / "android_shaders.log"})') from e
            if count == 0: raise BuildError(f'no shader translated (see {self.logs / "android_shaders.log"})')
            note = f'{count:,} of {expected:,} shaders, {tmp.stat().st_size / 2**20:,.0f} MB'
            # Unsupported shaders are deterministic for these inputs; retain their report on reuse.
            if not complete:
                note += f', {expected - count:,} failed (see shaders.dmsv.report.json)'
                say('[RED] ' + note)
            nsp.swap_in(tmp, self.dmsv)
            report.replace(published_report)
            product_cache.stamp(kf, key, self.dmsv, note, complete=complete, companions=(published_report,))
        self.index_temporal_shaders(kf)
        PROG.end(note)
        for d in (self.work / 'tmp').glob('shvk_*'): nsp.rmtree(d)   # legacy translator work folders

    def index_temporal_shaders(self, shader_receipt):
        """Run after either translation or validated DMSV reuse, with an independent receipt."""
        from porter import shader_provenance
        self.shader_product = None
        self.temporal_shaders = None
        import resolution_meta
        import temporal_shader_index
        PROG.set(step='indexing temporal shader bindings')
        output = self.aw / temporal_shader_index.NAME
        receipt = output.with_suffix('.key')
        try:
            # Reuse the bundle hash just validated by the shader stage. Avoid
            # rereading a large bundle merely to validate the small index.
            source = json.loads(shader_receipt.read_text(encoding='utf-8'))
            product = shader_provenance.describe(self.dmsv, source)
            if 'dmsv_header' not in source:
                source['dmsv_header'] = product['header']
                product_cache.write_json(shader_receipt, source)
            self.shader_product = product
            bundle_sha256 = product['sha256']
            analyzer = Path(temporal_shader_index.__file__)
            key = nsp.fingerprint(bundle_sha256, ('files', [analyzer, Path(resolution_meta.__file__)]))
            if product_cache.reused(receipt, key, output) is None:
                index = temporal_shader_index.build_index(self.dmsv, bundle_sha256)
                if source['stat'] != product_cache.file_state(self.dmsv):
                    raise ValueError('shader bundle changed during temporal analysis')
                product_cache.write_json(output, index)
                product_cache.stamp(receipt, key, output, f'{len(index["candidates"]):,} shader candidates')
            self.temporal_shaders = output
        except (OSError, ValueError, TypeError, KeyError, IndexError, RuntimeError) as exc:
            # Spatial rendering and the translated shader product remain valid.
            say(f'[RED] temporal shader analysis unavailable: {exc}')

    def pull_captures(self):
        """Shaders whose code no game file holds: the app saves each one the bundle lacks on the device (gfx_vk_shader.c vk_shader_missing), and they are
        pulled here into <build folder>/android/captured_shaders, kept from port to port, for shader_vk.py to translate into the bundle (Xenoblade Chronicles 3: effect and model shaders).
        Only for an install, which has the device; a device that cannot be reached leaves the captures already pulled"""
        adb = Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say)
        try:
            adb.pick()
            got = adb.pull_new(f'{datapack.files_folder(self.package)}/captured_shaders', self.aw / 'captured_shaders', pattern=lambda n: re.fullmatch(r'[0-9a-f]{16}\.bin', n))
        except AdbError as e: say(f'shaders captured on the device not pulled ({e})'); return
        if got: say(f'{len(got)} shader(s) missing from the bundle, captured on the device: {" ".join(n[:16] for n in got)}')

    def translator(self):
        """The shader translator (dm/gfx/tools/dmsh_xlate over dm/third_party/ryujinx) built from the repository's source with the player's .NET SDK, once for every game,
        in <user dir>/tools/dmsh_xlate: (dmsh_xlate.dll, the source's key). Not the iOS chain's prebuilt dm/gfx/tools/dmsh_xlate_bin, which only a Mac can rebuild
        (its lock fingerprints Apple's Metal compiler): Android takes a translator fix as soon as it is in the source.
        A build made for the phone (NX2A_DMSH_XLATE) is used as it is: the phone has no SDK to restore the packages with (no network) and its NuGet settings
        read never ends, so the phone does not build the translator but runs one that was built for it"""
        self.prebuilt_translator_previous_key = None
        pre = os.environ.get('NX2A_DMSH_XLATE') or (NXNATIVE.parent / 'tools' / 'dmsh_xlate')   # the build shipped with the phone
        if not Path(pre).is_dir() and not _has_network() and not _packages_cached():
            # without the prebuilt the translator has to be built here, and the restore needs the network: on the
            # phone that is a wait of minutes for a name server that never answers
            raise BuildError('the prebuilt shader translator is missing and the packages cannot be restored '
                             '(no network): the app was built without the C# tools (build_nx_extract.py needs '
                             'the .NET SDK)')
        if Path(pre).is_dir():
            src = Path(pre)
            if not (src / 'dmsh_xlate.dll').is_file(): raise BuildError(f'NX2A_DMSH_XLATE has no dmsh_xlate.dll: {src}')
            out = paths.user_dir() / 'tools/dmsh_xlate'
            inventory = product_cache.inventory(src)
            try:
                identical = product_cache.inventory(out) == inventory
            except (OSError, ValueError):
                identical = False
            if identical:
                # Old phone builds keyed receipts on timestamps of the installed
                # translator copy. Recover that key only after matching its bytes.
                self.prebuilt_translator_previous_key = nsp.fingerprint(
                    ('stat', out), ('cmd', ['dmsh_xlate', 'prebuilt']), env=self.env)
            else:
                tmp = out.with_name('dmsh_xlate.partial')
                nsp.rmtree(tmp)
                shutil.copytree(src, tmp)
                nsp.swap_in(tmp, out)
            return out / 'dmsh_xlate.dll', nsp.fingerprint('prebuilt-translator-v2', inventory)
        src = DM / 'gfx/tools/dmsh_xlate'; ryu = DM / 'third_party/ryujinx'
        def source_key():
            files = sorted([p for root in (src, ryu) for p in root.rglob('*') if p.is_file() and
                            (p.suffix in ('.cs', '.csproj', '.props', '.targets') or p.name in ('global.json', 'NuGet.Config', 'nuget.config'))
                            and not {'bin', 'obj'} & set(p.relative_to(root).parts)])
            return nsp.fingerprint([str(p.relative_to(DM)) for p in files], ('files', files),
                                   ('cmd', [str(self.tools['dotnet']), '--version']), env=self.env)
        key = source_key()
        out = paths.user_dir() / 'tools/dmsh_xlate'; kf = out.with_name('dmsh_xlate.key'); dll = out / 'dmsh_xlate.dll'
        if dll.is_file() and product_cache.reused(kf, key, out) is not None:
            return dll, nsp.fingerprint(key, product_cache.inventory(out))
        tmp = out.with_name('dmsh_xlate.partial'); nsp.rmtree(tmp)
        nsp.run([self.tools['dotnet'], 'build', src, '-c', 'Release', '-o', tmp, '-nologo', '-v', 'quiet'], self.logs / 'android_translator_build.log', env=self.env)
        if not (tmp / 'dmsh_xlate.dll').is_file(): raise BuildError(f'the translator built without dmsh_xlate.dll (see {self.logs / "android_translator_build.log"})')
        if source_key() != key: raise BuildError('translator inputs changed during build; port again')
        nsp.swap_in(tmp, out); product_cache.stamp(kf, key, out)
        return dll, nsp.fingerprint(key, product_cache.inventory(out))

    # ---- host: the Android host built for this profile with the player's NDK ----
    def host(self):
        self.refresh_worker_budget()
        PROG.stage('host', step=f'NDK {self.tools["ndk"].name}')
        product = getattr(self.o, 'collection_product', False)
        out = self.aw / (('host-collection-debug' if self.o.debug else 'host-collection') if product else
                         ('host-debug' if self.o.debug else 'host'))
        play = self.o.app or product
        # Player and collection products use libdmplay.so, standalone NativeActivity uses libdmhost.so.
        nsp.run([PY, DM / 'android/build.py', '--game', self.g.id, '--ndk', self.tools['ndk'], '--out', out,
                 '--play' if play else '--lib', '--jobs', str(self.o.jobs)] + ([] if self.o.debug else ['--release'])
                + (['--no-lsfg'] if self.o.no_lsfg else [])
                + (['--adrenotools'] if not prebuilt_loader() else []), self.logs / 'android_host.log', env=self.env)
        self.so = out / ('libdmplay.so' if play else 'libdmhost.so')
        if not self.so.is_file(): raise BuildError(f'build.py made no {self.so}')
        ph = out / 'gen' / self.g.id / 'game_profile.h'   # the profile the host was built from, for the data pack (porter host compares it with its checkout's)
        self.profile_h = file_hexdigest(ph, 'sha256') if ph.is_file() else None
        if product and not self.profile_h:
            raise BuildError('collection product host lacks its compiled profile identity')
        PROG.end(f'{self.so.stat().st_size / 2**20:.1f} MB')

    # ---- apk: the host as a NativeActivity app, signed with the player's key ----
    def fallback_split_apk(self, reason):
        """Export the game's original-style APK and companion data without recompiling."""
        say(f'{reason}; exporting a separate game APK plus companion -data folder. '
            'Both outputs are required; nx2android is not required to run it.')
        self.o.self_contained = False
        self.data(retry_split=True)
        self.result['mode'] = 'apk+data'
        self.result['self_contained'] = False
        return self.apk(retry_split=True)

    def apk(self, *, retry_split=False):
        if getattr(self.o, 'collection_product', False):
            self.result['mode'] = 'collection-product'
            return
        if self.o.app:   # the app's mode: the pack is the only artifact, the app runs the game itself
            self.result['mode'] = 'app'
            return
        if not retry_split:
            PROG.stage('APK')
        stem = app_stem(self.g, self.app_name)
        self.apk_path = self.o.out / f'{stem}.apk'; self.o.out.mkdir(parents=True, exist_ok=True)
        key = (self.o.game_update.key if self.o.game_update else
               signing.export_key(self.g.id if getattr(self, 'program_selection', None) else f'{self.app:016X}', package=self.package, previous_apk=self.apk_path))
        icon = self.icon()
        code = version_code(self.pkg_ver, self.o.vercode_offset)
        if self.o.vercode_offset: say(f'versionCode {code} ({self.pkg_ver} + 1 + offset {self.o.vercode_offset})')
        # The standalone Activity extracts the whole data pack into its own files directory before NativeActivity resumes.
        # Archive creation and APK assembly are streamed: large RomFS/shader trees never become one Python bytes object.
        data_assets = []
        if self.o.self_contained:
            pack = self.data_dir()
            if not (pack / 'nx2a-data.json').is_file(): raise BuildError(f'the data pack is incomplete: {pack}')
            # Stage the archive on the export volume, not scarce /data/app storage.
            archive = self.o.out / f'.{stem}.nx2a-data.zip.partial'
            checksum = self.aw / 'nx2a-data.sha256'
            archive.unlink(missing_ok=True)   # interrupted exports must not occupy disk on retry
            pack_bytes = sum(p.stat().st_size for p in datapack.embedded_files(pack))
            # Android APKs are classic ZIP files signed with v2. Reserve room for the
            # runtime, all known Vulkan/loader libraries, other assets and signing data.
            other_libs = list(dict.fromkeys(str(p) for p in
                (self.drivers() + self.loader_libs() + self.loader_so())))
            reserve = self.so.stat().st_size + sum(Path(p).stat().st_size for p in other_libs if Path(p).is_file()) + (32 << 20)
            archive_budget = 0xffffffff - reserve
            if archive_budget <= 0:
                raise BuildError('native runtime and drivers exceed the Android APK ZIP size budget')
            # Archive and signed APK may both exist on the export volume at once.
            remaining = shutil.disk_usage(self.o.out).free
            required = 2 * min(pack_bytes + (64 << 20), 0xffffffff) + (256 << 20)
            if remaining < required:
                return self.fallback_split_apk(
                    f'Not enough storage for a single-file APK (needs '
                    f'{required / 2**30:.1f} GiB of temporary space, '
                    f'only {remaining / 2**30:.1f} GiB free)')
            try:
                try:
                    archive_size, level = datapack.write_embedded_zip(pack, archive, archive_budget)
                except ValueError as e:
                    # Android APKs use classic ZIP offsets. If the game cannot fit
                    # even at maximum compression, retain the finished recompile
                    # and produce a per-game APK plus companion data instead.
                    if 'even maximum compatible ZIP compression cannot fit' in str(e):
                        archive.unlink(missing_ok=True)
                        return self.fallback_split_apk(
                            "Embedded game exceeds Android's APK size limit")
                    raise BuildError(str(e)) from e
                say(f'embedded data pack: {pack_bytes / 2**30:.2f} GiB raw -> '
                    f'{archive_size / 2**30:.2f} GiB (DEFLATE level {level})')
                # mkapk writes one temporary APK on the output filesystem and signs it in place.
                free = shutil.disk_usage(self.o.out).free
                if free < archive_size + (256 << 20):
                    raise BuildError(f'not enough storage for final APK assembly: '
                                    f'{free / 2**30:.1f} GiB free, '
                                    f'at least {(archive_size + (256 << 20)) / 2**30:.1f} GiB needed')
                digest = hashlib.sha256()
                with archive.open('rb') as src:
                    for block in iter(lambda: src.read(1 << 20), b''): digest.update(block)
                checksum.write_text(digest.hexdigest() + '\n', encoding='ascii')
            except BaseException as e:
                archive.unlink(missing_ok=True)
                if isinstance(e, OSError) and e.errno == errno.ENOSPC:
                    raise BuildError(f'not enough storage while compressing the data pack for the APK '
                                     f'(output: {self.o.out})') from e
                raise
            export_mode = self.aw / 'nx2a-export-mode'
            data_size = self.aw / 'nx2a-data.size'
            export_mode.write_text('1\n', encoding='ascii')
            data_size.write_text(f'{pack_bytes}\n', encoding='ascii')
            data_assets = [a for name, source in (
                ('nx2a-data.zip', archive), ('nx2a-data.sha256', checksum),
                ('nx2a-export-mode', export_mode), ('nx2a-data.size', data_size),
            ) for a in ('--asset', f'{name}={source}')]
        # Even a split APK needs the Java Activity: the native host must not start
        # before the companion-data folder is chosen and validated.
        external = self.external_activity()
        # Android 12+ does not dismiss the OS launch splash until a frame is
        # drawn. The NativeActivity cannot draw before its data import is
        # finished; launch a regular Java Activity first so the folder-picker,
        # extraction progress and any error are actually visible.
        activity = external[external.index('--activity') + 1]
        player_activity_file = self.aw / 'nx2a-player-activity'
        player_activity_file.write_text(activity + '\n', encoding='ascii')
        if '--launcher-activity' not in external:
            external += ['--launcher-activity', 'org.nx2a.BootstrapActivity']
        data_assets += ['--asset', f'nx2a-player-activity={player_activity_file}']
        if self.o.game_update and self.o.game_update.previous_companion:
            previous_path, previous_hash = self.o.game_update.previous_companion
            previous = self.aw / 'nx2a-previous-companion.json'
            previous.write_text(json.dumps({'path': previous_path, 'manifest_sha256': previous_hash}),
                                encoding='utf-8')
            data_assets += ['--asset', f'nx2a-previous-companion.json={previous}']
        # Resolve all driver and loader libraries before running the file-backed APK signer.
        # A prebuilt loader comes from tools/adrenotools, NOT this game's host output.
        # Adding both paths used to request host/libadrenotools.so even when it did not
        # exist, aborting an otherwise successful Xclipse port in build_zip_file().
        vulkan_libs = self.apk_vulkan_libraries()
        cmd = [PY, DM / 'android/apk/mkapk.py', self.so, self.apk_path, key, '--package', self.package, '--label', self.app_name, '--lib', 'dmhost',
               '--version-code', str(code), '--preserve-version-floor', '--version-name', self.display]
        if self.o.game_update:
            cmd += ['--upgrade-version-ceiling', str(min(version_code(self.pkg_ver, VERCODE_OFFSET_MAX), 2147483647))]
        if self.o.self_contained:
            cmd += data_assets
        else:
            cmd += data_assets
            pack = self.data_dir()
            manifest = pack / datapack.MANIFEST
            if not manifest.is_file():
                raise BuildError(f'companion game data is incomplete: {pack}')
            info = json.loads(manifest.read_text(encoding='utf-8'))
            descriptor = self.aw / 'nx2a-companion.json'
            descriptor.parent.mkdir(parents=True, exist_ok=True)
            descriptor.write_text(json.dumps({
                'schema': 1, 'folder': pack.name,
                'manifest_sha256': file_hexdigest(manifest, 'sha256'),
                'bytes': int(info.get('bytes', 0)),
                'title_id': str(info.get('title_id', '')),
            }, ensure_ascii=False) + '\n', encoding='utf-8')
            cmd += ['--data-root', str(pack), '--asset', f'nx2a-companion.json={descriptor}']
            from porter.upgrade_apk import companion_compatibility
            compatibility = self.aw / 'nx2a-upgrade-v1.json'
            if companion_compatibility(pack, compatibility):
                cmd += ['--asset', f'nx2a-upgrade-v1.json={compatibility}']
            else:
                say('Upgrade compatibility record unavailable; retain the original companion folder.')
        cmd += (['--landscape'] if self.ap.landscape else []) + icon + self.theme() + self.ui_font() + external + ([] if self.o.debug else ['--release'])
        cmd += (['--game-mode-performance'] if getattr(self, 'gl', None) is False else [])   # only NVN implements the mode's pacing policy; GL keeps OEM interventions
        cmd += [a for lib in vulkan_libs for a in ('--extra-so', str(lib))]
        cmd += [a for name, path in runtime_shader_license_assets().items() for a in ('--asset', f'{name}={path}')]
        try:
            nsp.run(cmd, self.logs / 'android_apk.log', env=self.env)
        finally:
            if self.o.self_contained:
                archive.unlink(missing_ok=True)
                checksum.unlink(missing_ok=True)
                export_mode.unlink(missing_ok=True)
                data_size.unlink(missing_ok=True)
        if self.o.self_contained:
            shutil.rmtree(self.data_dir(), ignore_errors=True)
            self.result.pop('data', None)
        self.result['apk'] = str(self.apk_path)
        if self.o.self_contained:
            self.result['self_contained'] = True
        PROG.end(f'{self.apk_path.name}, {self.apk_path.stat().st_size / 2**20:.1f} MB')

    def external_activity(self):
        javac = shutil.which('javac')
        roots = toolchain._sdk_roots()
        platforms = [p for root in roots for p in (root / 'platforms').glob('android-*/android.jar')]
        d8s = [p for root in roots for p in (root / 'build-tools').glob('*/d8' + ('.bat' if os.name == 'nt' else ''))]
        def version(p): return tuple(int(x) for x in re.findall(r'\d+', p.parent.name))
        prebuilt = DM.parent.parent / 'tools' / 'game-activity.dex'
        if not javac or not platforms or not d8s:
            if prebuilt.is_file():
                # The phone payload ships this DEX, compiled on the desktop when the app APK was packaged.
                # Do not require a JDK or Android SDK on the phone; use the direct game Activity (no optional launcher).
                activity = 'KeyboardExternalActivity' if self.o.native_keyboard else 'ExternalActivity'
                return ['--dex', prebuilt, '--activity',
                        'org.nx2a.' + activity if self.o.external_display else 'org.nx2a.GameActivity']
            raise BuildError('standalone APK export needs the bundled game-activity.dex or javac plus an Android SDK platform/build-tools (set ANDROID_HOME)')
        platform, d8 = max(platforms, key=version), max(d8s, key=version)
        out = self.aw / 'external-activity'; classes, dex = out / 'classes', out / 'dex'
        shutil.rmtree(out, ignore_errors=True); classes.mkdir(parents=True); dex.mkdir()
        sources = sorted((DM / 'android/java/org/nx2a').glob('*.java'))
        nsp.run([javac, '-source', '8', '-target', '8', '-classpath', platform, '-d', classes, *sources], self.logs / 'android_external_java.log', env=self.env)
        dex_inputs = sorted(classes.rglob('*.class'))
        launcher = launcher_dex()
        if launcher: dex_inputs.append(launcher)   # merge the optional language/driver launcher with the standalone Activity classes
        nsp.run([d8, '--min-api', '29', '--lib', platform, '--output', dex, *dex_inputs], self.logs / 'android_external_dex.log', env=self.env)
        activity = 'KeyboardExternalActivity' if self.o.native_keyboard else 'ExternalActivity'
        args = ['--dex', dex / 'classes.dex', '--activity', 'org.nx2a.' + activity if self.o.external_display else 'org.nx2a.GameActivity']
        if launcher: args += ['--launcher-activity', 'com.nx2a.launcher.LauncherActivity']
        return args

    def theme(self):
        """The on-screen gamepad's theme: only the game's own pack goes in the APK (dm/android/themes/themes.tsv maps title IDs to packs; a game with no row
        gets the ergo pack), as assets/overlay/ (theme.tsv and an atlas per layout), which the app reads at its first frame (dm/android/overlay_theme.c)"""
        files = self.theme_files()
        if not files: return []
        self.result['theme'] = android_profile.theme(self.g.id).name; say(f'gamepad theme: {self.result["theme"]}')
        return [a for name, src in files.items() for a in ('--asset', f'{name}={src}')]

    def theme_files(self):
        """The theme's files ({name in the pack: source}, overlay/ of the pack), or None without them. The APK carries them as assets/overlay/
        (theme()); the player's app has no APK assets, and its pack carries them as plain files (overlay_theme.c falls back to the pack)"""
        pack = android_profile.theme(self.g.id)
        files = [pack / 'theme.tsv'] + [pack / f'{lay}.png' for lay in android_profile.LAYOUTS]
        if missing := [f.name for f in files if not f.is_file()]:
            say(f'[RED] the gamepad theme {pack.name} has no {", ".join(missing)}: the app draws its gamepad without a theme'); return None
        return {f'overlay/{f.name}': f for f in files}

    def ui_font(self):
        """The overlay's font (dm/android/overlay_theme.c dm_overlay_font) and, as its license asks, the license files beside it, as assets/font/"""
        return [a for n, f in ui_font_assets().items() for a in ('--asset', f'{n}={f}')]

    def icon(self):
        """mkapk's icon arguments: the game's icon (nx_extract saves the control data's English one as icon.jpg) as a 256 px PNG, and an adaptive icon's layers
        (Android 8+ launchers draw a plain icon small on a white disc): the icon fills the 72 dp the launcher's mask shows, over a blurred copy that fills
        the 108 dp layer. [] without Pillow or an icon"""
        src = next((d / 'icon.jpg' for d in (self.game, self.base) if (d / 'icon.jpg').exists()), None)
        if not src: say('[RED] no game icon in the extraction: the app gets the system\'s default icon'); return []
        try: from PIL import Image, ImageFilter
        except ImportError: say('[RED] no Pillow (pip install pillow): the app gets the system\'s default icon'); return []
        art = Image.open(src).convert('RGB'); plain, fg, bg = self.aw / 'icon.png', self.aw / 'icon_fg.png', self.aw / 'icon_bg.png'
        art.resize((256, 256), Image.LANCZOS).save(plain)
        layer, shown = 432, 288   # 108 dp and 72 dp at 4 px per dp
        art.resize((layer, layer), Image.LANCZOS).filter(ImageFilter.GaussianBlur(24)).save(bg)
        top = Image.new('RGBA', (layer, layer)); top.paste(art.resize((shown, shown), Image.LANCZOS), ((layer - shown) // 2,) * 2); top.save(fg)
        return ['--icon', plain, '--icon-fg', fg, '--icon-bg', bg]
    def icon_png(self):   # the game's icon as a plain 256 px PNG (the app's data pack carries it); None without Pillow or an icon
        self.icon()   # it writes the plain PNG (and the adaptive icon's layers)
        p = self.aw / 'icon.png'
        return p if p.is_file() else None

    # ---- data: the files the app reads from its files folder ----
    def drivers(self):
        """The Vulkan drivers the APK carries: --vulkan-driver first, then the folder's (the launcher's list)"""
        out = [self.o.vulkan_driver] if self.o.vulkan_driver else []
        if self.o.vulkan_driver_dir:
            out += sorted(f for f in self.o.vulkan_driver_dir.glob('*.so') if f.is_file())
        return out

    def loader_libs(self):
        """The hooks the data pack carries: the loader itself is the app's own (its native library folder, where the
        linker finds it by name), the hooks travel with the host (the host hands the loader the folder it sits in, and
        the loader looks the hooks up there). A pack with no driver of its own still carries them: the player may
        install one in the app and pick it for this game"""
        pre = [p for p in prebuilt_loader() if p.name in ADRENOTOOLS_HOOKS]
        if pre: return pre
        return [self.so.parent / n for n in ADRENOTOOLS_HOOKS]

    def loader_so(self):
        """The loader itself, for the per-game APK: its own lib folder is where the linker finds it by name"""
        pre = [p for p in prebuilt_loader() if p.name == ADRENOTOOLS_LOADER]
        if pre: return pre
        f = self.so.parent / ADRENOTOOLS_LOADER
        return [f] if f.is_file() else []

    def apk_vulkan_libraries(self):
        """Complete, unique set of libraries for a standalone game's APK.

        The phone's prebuilt libadrenotools and hooks must be used from their
        actual paths. Neither a custom RADV Xclipse driver nor an Adreno driver
        requires another copy in the game's host output. Android extracts only
        lib*.so names, so normalize every bundled driver (not just the default).
        """
        loader = {}
        for path in self.loader_libs() + self.loader_so():
            if path.is_file() and path.stat().st_size:
                loader[path.name] = path
        missing = sorted(set(ADRENOTOOLS_LIBS) - loader.keys())
        if missing:
            raise BuildError('Vulkan driver loader is incomplete: ' + ', '.join(missing)
                             + '; rebuild the nx2androidX app with build_adrenotools.py')

        packaged_drivers = {}
        for source in self.drivers():
            name = driver_lib_name(source)
            if name in loader or name in ('libdmhost.so', 'libdmplay.so'):
                raise BuildError(f'--vulkan-driver: {name} conflicts with the port runtime')
            previous = packaged_drivers.get(name)
            if previous is not None:
                if previous != source.resolve():
                    raise BuildError(f'Vulkan driver filename collision: {name} from {previous} and {source}')
                continue
            if not source.is_file() or not source.stat().st_size:
                raise BuildError(f'Vulkan driver is missing or empty: {source}')
            packaged_drivers[name] = source.resolve()

        result = list(loader.values())
        for name, source in packaged_drivers.items():
            if source.name != name:
                target = self.so.parent / name
                if source != target.resolve():
                    shutil.copyfile(source, target)
                say(f'--vulkan-driver: {source.name} is packed as {name} (Android extracts only lib*.so libraries)')
                result.append(target)
            else:
                result.append(source)
        return result

    def pack_dir_root(self):
        """The folder that will hold the data pack. The app may put it on the removable card (NX2A_PACK_DIR);
        without it the pack goes beside the build folders, on the phone's own storage"""
        given = os.environ.get('NX2A_PACK_DIR', '').strip()
        if given: return Path(given).expanduser()
        return self.work_root.parent / 'ports'

    def data_dir(self):
        """Where the data pack goes (and where the game reads its files from): the pack's own name in the output folder.
        The app's mode: the pack goes to the app's own folder, beside the build folders (the same volume, so the pack is written next to the build's files).
        The shared storage cannot hard link them (another volume), so a pack there is a copy of the whole game: minutes, and it breaks.
        The app may put the pack on the removable card (NX2A_PACK_DIR): there it is a copy all the same (Android's SELinux never lets an app link),
        and the build's own folder stays on the phone's storage, where the programs that run during the build can live"""
        if getattr(self.o, 'collection_product', False):
            return self.aw / 'collection-product'
        stem = f'{app_stem(self.g, self.app_name)}-data'
        if self.o.app: return self.pack_dir_root() / stem
        if self.o.self_contained: return self.aw / 'embed-pack'   # private staging: hardlinks or symlinks, no multi-GB copy
        return self.o.out / stem

    def data(self, *, retry_split=False):
        if not self.o.app and not self.o.self_contained:
            safe_out = public_split_export_dir(self.o.out)
            if safe_out != self.o.out:
                say(f'standalone APK + data cannot be read from Android/data of another app; '
                    f'exporting both together in {safe_out}')
                self.o.out = safe_out
                try:
                    self.o.out.mkdir(parents=True, exist_ok=True)
                except OSError as e:
                    raise BuildError(f'cannot create accessible standalone game export directory {safe_out}: {e}') from e
        if retry_split:
            PROG.set(step='exporting companion game data (single APK is too large)')
        else:
            PROG.stage('data pack', step='button-icon font')
        font_env, font_files = self.button_font()
        shared_env, shared_files = self.shared_font()
        font_env, font_files = font_env + shared_env, {**font_files, **shared_files}
        dst = self.data_dir()
        direct = getattr(self, 'direct_romfs_pack', None)
        if direct is not None and (dst != direct or getattr(self.ap, 'romfs_zstd', False)):
            raise BuildError('direct companion staging no longer matches the final export; '
                             'the extracted RomFS has been preserved')
        files = {**self.fps_files, **font_files}
        host = icon = None; drivers = []
        romfs, romfs_at, zenv = self.game / 'RomFS', None, []
        if getattr(self.ap, 'romfs_zstd', False) and romfs.is_dir():   # android.tsv romfs zstd: packed copies of the files that compress, made once into the build folder; the rest stay links to the extraction
            PROG.set(step='compressing the RomFS', done=0, total=1, unit='B')
            nf, npk, raw, out = romfs_pack.pack_tree(romfs, self.aw / 'romfs_zstd' / self.pkg_ver, self.o.jobs, progress=lambda d, t: PROG.set(step='compressing the RomFS', done=d, total=t, unit='B'))
            say(f'RomFS compressed: {npk:,} of {nf:,} files packed, {raw / 2**30:.1f} GB -> {out / 2**30:.1f} GB on the device')
            romfs, zenv = self.aw / 'romfs_zstd' / self.pkg_ver, ['DM_ROMFS_ZSTD=1']
        if self.o.app or getattr(self.o, 'collection_product', False):   # player ABI host, drivers, icon and theme
            # the app's mode: the pack points at the build folder's own RomFS instead of copying it (the same game twice on the phone is too much).
            # The pack's env.txt says where the host reads it from, and the manifest says the same, so the app knows the pack needs that folder.
            # A game without a RomFS (an OpenGL ES one) has none to point at: the pack keeps no RomFS, as before.
            # With the RomFS compressed (android.tsv romfs zstd) it points at the packed folder in the build workspace, which is where the packer wrote it.
            if self.o.app and romfs.is_dir():
                romfs_at, romfs = str(romfs), None
            host = 'host/libdmplay.so'
            files[host] = self.so
            if theme := self.theme_files(): files.update(theme)
            if src := self.icon_png(): icon = 'icon.png'; files[icon] = src
            for d in self.drivers() + self.loader_libs(): files[f'drivers/{d.name}'] = d
            drivers = sorted({f'drivers/{d.name}' for d in self.drivers() + self.loader_libs()})
        man = datapack.build(dst, profile=self.ap, version=self.pkg_ver, display=self.display, patched=self.patched, romfs=romfs, romfs_at=romfs_at, shaders=self.dmsv,
                             temporal_shaders=getattr(self, 'temporal_shaders', None),
                             shader_product=getattr(self, 'shader_product', None),
                             aoc=self.aoc, sysdata=self.sysdata, language=self.lang, package=self.package, env=self.fps_env + font_env + zenv + (['DM_VK_MT_REPLAY=1'] if self.o.mt_replay else [])
                             + ([f'DM_VK_DRIVER={driver_lib_name(self.o.vulkan_driver)}'] if self.o.vulkan_driver else []), settings=TOUCH_SETTINGS if self.o.touch else None,
                             files=files, text=self.lists(), host=host, icon=icon, drivers=drivers, profile_h=getattr(self, 'profile_h', None),
                             pack_base=str(dst) if self.o.app else '.',   # all standalone packs are relocatable: native env_file resolves relative paths against the chosen data root
                             progress=lambda what: PROG.set(step=f'linking {what}'), require_links=self.o.self_contained,
                             program_identity=(dict(application_id=f'{self.app:016X}', program_id=self.g.id,
                                                    source=self.program_selection.source, extraction_key=self.program_key,
                                                    **({'source_set_key': self.collection_source_key}
                                                       if getattr(self.o, 'collection_product', False) else {}))
                                               if getattr(self, 'program_selection', None) else None))
        if getattr(self.o, 'collection_product', False):
            PROG.set(step='sealing collection product')
            try:
                collection_payload.seal(dst)
            except (OSError, ValueError) as e:
                raise BuildError(f'cannot seal collection product: {e}') from e
        self.data_path = dst; self.result['data'] = str(dst)
        if retry_split:
            PROG.set(step='companion game data ready')
        else:
            PROG.end(f'{man["files"]:,} files, {man["bytes"] / 2**30:.1f} GB')

    def lists(self):
        """The launcher's lists: the languages the game supports (languages.txt) and the drivers the APK carries (drivers.txt).
        The device's own driver is the first choice: a driver in the folder is only used when the player picks it (the page)"""
        langs = []
        for code in self.langs:
            name = next((n for c, n in nacp.LANGUAGES if c == code), '')
            langs.append(f'{code}\t{name}')
        return {'languages.txt': '\n'.join(langs) + ('\n' if langs else ''),
                'drivers.txt': ''.join(f'{d.name}\n' for d in self.drivers())}

    def shared_font(self):
        """The font the game's shared font is: the player's own (--shared-font) or the one the tools ship
        (dm/tools/shared_cjk.ttf: the Latin base with the CJK glyphs merged in, the shape a game that parses the
        shared font expects, dm/tools/cjk_font.py builds it). The host has none of the console's own fonts, and
        the system's Latin one has no CJK glyphs, so a game in Chinese drew its menus as "?" (dm/host/hle_sdk16.c).
        The app's mode points at the shipped font where it lies (the payload), so the pack does not carry it and
        the path does not change when the pack moves; the desktop's mode puts it in the pack, which the install
        copies into the app's files folder on the device.
        Returns (env.txt rows, pack files); none without a font"""
        if self.o.shared_font:   # the player's own font: it goes in the pack, the host reads it from the pack root in standalone APKs
            if not self.o.app: return ['DM_SHARED_FONT=standard.ttf'], {'standard.ttf': self.o.shared_font}
            dest = self.data_dir() if self.o.app else datapack.files_folder(self.package)
            return [f'DM_SHARED_FONT={dest}/standard.ttf'], {'standard.ttf': self.o.shared_font}
        if not SHARED_CJK.is_file():
            say('[RED] the shared font is missing (dm/tools/shared_cjk.ttf): the game\'s Chinese text will draw as "?"')
            return [], {}
        if self.o.app: return [f'DM_SHARED_FONT={SHARED_CJK}'], {}
        if not self.o.app: return ['DM_SHARED_FONT=standard.ttf'], {'standard.ttf': SHARED_CJK}
        dest = datapack.files_folder(self.package)
        return [f'DM_SHARED_FONT={dest}/standard.ttf'], {'standard.ttf': SHARED_CJK}

    def button_font(self):
        """The stand-in for the system's Nintendo extension shared font: the controller-button icons in game text (U+E0E0 = A; Super Mario Bros. Wonder's menus showed '?' without it), which
        the host serves for shared-font type 5 (hle_sdk16.c, DM_SHARED_FONT_EXT). make_ext_font.py draws it, as the Mac and iOS builds do, made again when the tool or the letters change.
        Returns (env.txt rows, pack files); none without fontTools or a letter font, and the icons draw as '?'"""
        letters = next((Path(p) for p in LETTER_FONTS if Path(p).is_file()), None)
        try: import fontTools   # noqa: F401 (make_ext_font.py runs with this Python)
        except ImportError: letters, why = None, 'no fontTools (pip install fonttools)'
        else: why = 'no bold system font for the letters'
        if not letters: say(f'[RED] {why}: the button icons in the game\'s text draw as "?"'); return [], {}
        d = self.aw / 'font'; ttf, kf = d / 'nintendo_ext.ttf', d / 'nintendo_ext.key'
        key = nsp.fingerprint(('files', [DM / 'tools/make_ext_font.py', letters]))
        if not (ttf.is_file() and nsp.reused(kf, key) is not None):
            nsp.rmtree(kf); d.mkdir(parents=True, exist_ok=True)
            nsp.run([PY, DM / 'tools/make_ext_font.py', ttf, letters], self.logs / 'make_ext_font.log', env=self.env)
            kf.write_text(f'{key}\n')
        return [f'DM_SHARED_FONT_EXT={"nintendo_ext.ttf" if not self.o.app else self.data_dir() / "nintendo_ext.ttf"}'], {'nintendo_ext.ttf': ttf}

    # ---- install (optional) ----
    def install(self):
        if self.o.app: return   # the app's mode: no APK, the app runs the game itself
        if self.o.self_contained:
            from porter.adb import Adb
            Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say).install(self.apk_path, self.package, replace_signer=self.o.replace_signer)
            return
        install.install(self.apk_path, self.data_path, self.tools['adb'], self.o.device or self.cfg.get('device'), replace_signer=self.o.replace_signer,
                        romfs_at=self.o.romfs_at, romfs_push=self.o.romfs_push)


def emit_result(r):   # the last JSON event of a port (the GUI's done screen); a summary line in the other modes
    if PROG.mode == 'json': PROG._json({'ev': 'result', **r})
