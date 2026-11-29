# The command line (python -m porter …). Every command the GUI uses is here, so a port runs the same headless. Exit codes: 0 done, 1 error, 130 interrupted.
import argparse, json, os, sys
from pathlib import Path


def _parser():
    ap = argparse.ArgumentParser(prog='porter', description='Port your own Switch game files into a self-contained Android APK or a legacy data pack (docs/ARCHITECTURE.md).')
    sub = ap.add_subparsers(dest='cmd', required=True)
    d = sub.add_parser('doctor', help='check the tools a port needs'); d.add_argument('--json', action='store_true'); d.add_argument('-k', '--keys')
    p = sub.add_parser('profiles', help='list the games the tool can port'); p.add_argument('--all', action='store_true', help='also the iOS profiles not ported to Android'); p.add_argument('--json', action='store_true')
    i = sub.add_parser('inspect', help='what a game holds and whether it can be ported'); i.add_argument('folder', help='the game file (NSP / XCI / NSZ / XCZ) or the folder with it'); i.add_argument('--json', action='store_true')
    i.add_argument('-k', '--keys', help='prod.keys (default: the configured one): reads the title ID of a dump with no [title ID] in its name')
    po = sub.add_parser('port', help='port a game to a standalone APK or a legacy data pack')
    po.add_argument('folder', help='the game file (NSP / XCI / NSZ / XCZ) or its folder: the updates and the DLC next to it are taken')
    po.add_argument('-k', '--keys', help='prod.keys (default: the configured one)')
    po.add_argument('-o', '--out', help='output folder for the APK or legacy data pack (default: the game folder)')
    po.add_argument('-p', '--version', default='', help='version to pack, v<N> (default: the newest in the folder)')
    po.add_argument('--program', default='', help='experimental standalone secondary program title ID; requires --self-contained-apk and explicit -p v<N> (not a collection APK)')
    po.add_argument('-l', '--language', default='', help='game language, a code or a name (default: English)')
    po.add_argument('--language-preferred', default='',
                    help="the language the device is set to (zh-CN, ko, ...): the pack follows it when the game has it. A wish, not a demand: "
                         "the port never fails for it, and the game's own first language is packed when it does not have it")
    po.add_argument('--app-name', default='', help='the app\'s name on the device (default: the game\'s name)')
    mode = po.add_mutually_exclusive_group()
    mode.add_argument('--app', action='store_true', dest='app',
                      help="the nx2android app's mode (the default): no APK and no install step — the data pack carries the host "
                           "(libdmplay.so), the Vulkan drivers and the icon, and the app runs the game itself")
    mode.add_argument('--game-apk', action='store_false', dest='app',
                      help="legacy split-folder APK: the game data stays in a companion -data directory; use --self-contained-apk for one complete APK; APK install options work with either mode")
    mode.add_argument('--self-contained-apk', action='store_true', dest='self_contained',
                      help='export one installable APK per game, with the complete data pack embedded and extracted on first launch')
    mode.add_argument('--collection-product', action='store_true',
                      help='stage a relocatable player-ABI pack for one explicit collection program; not an APK')
    po.set_defaults(app=True)
    po.add_argument('--install', action='store_true', help='install the exported APK on the connected device afterwards')
    po.add_argument('--device', default='', help='adb serial of the device to install on')
    po.add_argument('--replace-signer', action='store_true', help='uninstall an app of the same package signed with another key first (deletes its saves)')
    po.add_argument('--debug', action='store_true', help='a development build: debug information, debuggable, DM_CTL key presses')
    po.add_argument('--allow-damaged-media', action='store_true', help='explicitly retain unverified Movie/*.webm or Sound/*.bfstm after a verified retry; may cause playback defects')
    po.add_argument('--experimental', action='store_true', help='try a game not ported to Android yet (a profile guessed from a survey of its files; it may not start)')
    po.add_argument('--package', default='', help="the app's package instead of the profile's (a test install beside another build of the game) (with --game-apk or --self-contained-apk)")
    po.add_argument('--native-keyboard', action='store_true', help='use the Android Unicode keyboard (requires JDK and Android SDK platform/build-tools)')
    po.add_argument('--external-display', action='store_true', help='build the external-screen gamepad activity (requires Android SDK platform and build-tools)')
    po.add_argument('--fps60', action='store_true', help='60 fps: the profile\'s own frame-rate cap, else the community\'s FPSLocker-Warehouse config of the game\'s build, fetched from GitHub')
    po.add_argument('--touch', action='store_true',
                    help='a game played by touch: the on-screen gamepad starts hidden, so every touch but the menu button\'s goes to the game (the pause menu shows it again; '
                         'the first launch\'s default: the app keeps the player\'s own settings)')
    po.add_argument('--mt-replay', action='store_true',
                    help='multithread replay: the game\'s Vulkan commands are recorded on a thread of their own (DM_VK_MT_REPLAY=1 in env.txt), for a game whose replay '
                         'thread holds its frame rate back; it needs a port again (or env.txt edited) to turn off')
    po.add_argument('--vulkan-driver', default=None, metavar='FILE',
                    help='an arm64 Vulkan driver library (.so, such as Mesa\'s Turnip for Adreno) to pack in the data pack and use instead of the device\'s own driver '
                         '(DM_VK_DRIVER in env.txt); the app falls back to the device\'s driver when the library does not load. A library not named lib*.so '
                         '(vulkan.purple.so) is packed as lib<name>, the only names Android extracts')
    po.add_argument('--vulkan-driver-dir', default=None, metavar='DIR',
                    help='a folder of arm64 Vulkan driver libraries (.so, such as Mesa\'s Turnip for Adreno): the pack carries them all and the app\'s configuration panel lets '
                         'the player pick one (the device\'s own driver is the first choice); needs --vulkan-driver or this folder alone')
    po.add_argument('--shared-font', default=None, metavar='FILE',
                    help='a TrueType font (.ttf, one font, not a collection) to pack as the system font the game asks for, instead of the device\'s Roboto: one with CJK '
                         'characters shows the Chinese and Korean text of a game that draws it with the system font (DM_SHARED_FONT in env.txt); never shipped with the tool')
    po.add_argument('--firmware', default=None, metavar='DIR',
                    help="a folder of your console's system content files (.nca: its firmware dump, NAND SYSTEM Contents/registered) for a game that reads system data "
                         "(android.tsv sysdata: Mario Kart 8 Deluxe's Mii heads come from MiiModel); never shipped with the tool (default: the configured one)")
    po.add_argument('--vercode-offset', type=int, default=None, metavar='N',
                    help='add N (0-65535) to the APK\'s versionCode, so a rebuild of the same game version installs over a build with a higher one and keeps its saves '
                         '(default: $NX2A_VERCODE_OFFSET, else 0) (with --game-apk or --self-contained-apk)')
    po.add_argument('--alias-headroom', type=int, default=None, metavar='GB',
                    help='GB (0-48) of extra guest address space (the alias region) for a game with virtual address memory, for a game whose log shows '
                         '"AllocateAddressRegion refused (0x1803)" before it crashes; it uses no memory (default: 8 for a game version the profile was not '
                         'brought up on, none for one it was)')
    _romfs_at(po, 'with --install: ')
    po.add_argument('--jobs', type=int, default=None)
    po.add_argument('--no-lsfg', action='store_true',
                    help='build the host without the frame generation (the lsfg/ code): the host is then smaller and the frame generation '
                         'reports "not in this build" (dm/android/build.py --no-lsfg)')
    po.add_argument('--progress', default='auto', choices=('auto', 'bar', 'lines', 'json', 'off'), help='json: one JSON event per line, for the GUI')
    rt = sub.add_parser('rebuild-runtime', help='rebuild a pack runtime without the original game files')
    rt.add_argument('pack')
    rt.add_argument('--no-lsfg', action='store_true')
    rt.add_argument('--allow-profile-drift', action='store_true',
                    help='rebuild with the profile the game has now even when it is not the one the pack was built with '
                         '(that profile is the one a full re-port would use too; the game may behave differently than when it was ported)')
    rt.add_argument('--jobs', type=int, default=None)
    rt.add_argument('--progress', choices=('json', 'lines'), default='lines')
    up = sub.add_parser('upgrade-apk', help='rebuild only the runtime of an existing standalone APK')
    up.add_argument('apk')
    up.add_argument('-o', '--out', required=True)
    up.add_argument('--data', help='existing companion data folder for a split APK')
    up.add_argument('--key', help='original APK signing key (default: match a saved title or legacy key)')
    up.add_argument('--jobs', type=int, default=None)
    up.add_argument('--no-lsfg', action='store_true')
    up.add_argument('--debug', action='store_true')
    up.add_argument('--game-update', help='game update dump to apply through the port pipeline')
    up.add_argument('--base', help='original base dump for --game-update')
    up.add_argument('--package', help='package ID of the selected APK for --game-update')
    up.add_argument('--version-floor', type=int, default=0)
    up.add_argument('--keys')
    up.add_argument('--firmware')
    up.add_argument('--touch', action='store_true')
    up.add_argument('--fps60', action='store_true')
    up.add_argument('--mt-replay', action='store_true')
    up.add_argument('--alias-headroom', type=int)
    up.add_argument('--shared-font')
    up.add_argument('--cancel-file', help=argparse.SUPPRESS)
    ins = sub.add_parser('install', help='install a port made earlier'); ins.add_argument('data', help='the data pack folder (<App>-data)'); ins.add_argument('--apk', help='the APK (default: <App>.apk beside the pack)')
    ins.add_argument('--device', default=''); ins.add_argument('--replace-signer', action='store_true'); ins.add_argument('--progress', default='auto', choices=('auto', 'bar', 'lines', 'json', 'off'))
    _romfs_at(ins)
    dv = sub.add_parser('devices', help='the devices adb sees'); dv.add_argument('--json', action='store_true')
    t = sub.add_parser('tools', help='list, or download, the missing tools (Android NDK, .NET SDK, platform-tools) from Google and Microsoft')
    t.add_argument('--download', action='store_true', help='download and unpack them into the nx2android folder (you accept their licenses)')
    t.add_argument('--only', default='', help='these instead of the missing ones: ndk, dotnet, adb (comma-separated)'); t.add_argument('--json', action='store_true')
    t.add_argument('--progress', default='auto', choices=('auto', 'bar', 'lines', 'json', 'off'))
    c = sub.add_parser('config', help='show or change the saved settings'); c.add_argument('key', nargs='?'); c.add_argument('value', nargs='?')
    sv = sub.add_parser('saves', help="a game's save between the device and this PC: list, export, import (a console's save too)")
    svs = sv.add_subparsers(dest='saves_cmd', required=True)
    sa = svs.add_parser('apps', help='the ported games installed on the device')
    sl = svs.add_parser('list', help="the save folders in the app's files folder (saves/), newest first")
    se = svs.add_parser('export', help="the game's save to a folder here: a fresh export (the app is stopped, started to export, and ends), or --name one already there")
    se.add_argument('dest', nargs='?', default='.', help='the folder to put it in (default: here)'); se.add_argument('--name', default='', help='a save folder on the device instead of a fresh export')
    si = svs.add_parser('import', help="a save folder or .zip as the game's save (a console's, as its save tools copy it, or an export); the save it replaces is exported first on the device")
    si.add_argument('src', help='the save folder (its files at the top, as the game keeps them) or a .zip of it; <folder>.device beside it is the device save')
    si.add_argument('--name', default='', help="its folder name on the device (default: the folder's or the .zip's)")
    for x in (sa, sl, se, si):
        x.add_argument('--device', default='', help='adb serial (default: the configured device, else the only one)'); x.add_argument('--json', action='store_true')
        if x is not sa: x.add_argument('--package', default='', help='the app (default: the only ported game installed)')
    dr = sub.add_parser('driver', help='another Vulkan driver for a port on the device, without the game files: its APK is rebuilt with the library and signed again (the saves stay)')
    drg = dr.add_mutually_exclusive_group(required=True)
    drg.add_argument('library', nargs='?', help='the driver library (.so, such as Mesa\'s Turnip); the app must have been ported with --vulkan-driver once')
    drg.add_argument('--system', action='store_true', help='no driver library: the device\'s own driver')
    dr.add_argument('--package', default='', help='the app (default: the only ported game installed)')
    dr.add_argument('--device', default='', help='adb serial (default: the configured device, else the only one)'); dr.add_argument('--json', action='store_true')
    hs = sub.add_parser('host', help="a port on the device brought to this version's host, without the game files: its libdmhost.so is built again from the profile (the saves and the game's data stay)")
    hs.add_argument('--package', default='', help='the app (default: the only ported game installed)')
    hs.add_argument('--device', default='', help='adb serial (default: the configured device, else the only one)')
    hs.add_argument('--jobs', type=int, default=os.cpu_count() or 8); hs.add_argument('--json', action='store_true')
    return ap


def _romfs_at(p, when=''):   # install's --romfs-at / --romfs-push (porter/install.py)
    p.add_argument('--romfs-at', default=None, metavar='FOLDER',
                   help=when + 'read the game\'s RomFS from this folder on the device (e.g. /sdcard/Games/<game>/romfs, a dump another app also reads, or a folder on the SD card) '
                        'instead of a copy in the app\'s files folder: the folder must hold exactly the pack\'s RomFS (names and sizes, and the content of a sample), the app is given All files access, '
                        'and a copy an earlier install left in the files folder is deleted. Later installs keep the folder; "app" moves the RomFS back into the files folder')
    p.add_argument('--romfs-push', action='store_true', help='with --romfs-at: push the pack\'s RomFS into that folder first (an empty folder, or one of this game; nothing there is deleted)')


def _print_json(obj): print(json.dumps(obj, ensure_ascii=False, indent=2))


def cmd_doctor(a):
    from porter import toolchain
    rows = toolchain.checks(keys=a.keys)
    if a.json: _print_json([r.as_dict() for r in rows])
    else:
        for r in rows: print(f'{"ok " if r.ok else ("!! " if r.required else "-- ")} {r.name:15} {r.detail}' + (f'\n{"":19}→ {r.fix}' if r.fix and not r.ok else ''))
    return 0 if all(r.ok or not r.required for r in rows) else 1


def cmd_profiles(a):
    from porter import profiles
    rows = profiles.all_entries(android_only=not a.all)
    if a.json: _print_json([r.as_dict() for r in rows]); return 0
    for r in rows: print(f'{r.id}  {r.status:12} {r.name}' + (f'  ({r.tested})' if r.tested else ''))
    return 0


def cmd_inspect(a):
    import contextlib
    from porter import pipeline
    from porter.upstream import BuildError
    try:
        with contextlib.redirect_stdout(sys.stderr if a.json else sys.stdout):
            info = pipeline.inspect(a.folder, a.keys)   # keep JSON stdout one document for the GUI
    except BuildError as e:
        if a.json: _print_json({'error': str(e)})
        else: print(e, file=sys.stderr)
        return 2
    if a.json: _print_json(info); return 0 if info['supported'] else 2
    print(f'{info["title_id"]}  {info.get("name", "")}\n  base: {info["base"]}')
    for u in info['updates']: print(f'  update {u["version"]}: {u["file"]}')
    for d in info['dlc']: print(f'  DLC {d["title_id"]}: {d["file"]}')
    if info.get('pack'): print(f'  packs {info["pack"]} (versions in the folder: {", ".join(info["versions"])})')
    if info['android']: print(f'  Android: {info["android"]["status"]}' + (f', tested on {info["android"]["tested"]}' if info['android']['tested'] else ''))
    if info['reason']: print(f'  {info["reason"]}')
    if info.get('experimental'): print('  porter port --experimental tries it')
    return 0 if info['supported'] else 2


def _with_progress(mode, fn):
    from porter.upstream import BuildError, PROG, nsp
    PROG.mode = nsp.progress_mode(mode)
    environ = dict(os.environ)
    try:
        fn(); return 0
    except BuildError as e:
        PROG.close(ok=False)
        PROG.say(f'[RED] {e}')
        cause = e
        while cause is not None:
            if isinstance(cause, nsp.BuildToolError) and cause.returncode in (-1, -2, -9, -15):
                return 128 - cause.returncode
            cause = cause.__cause__
        return 1
    except KeyboardInterrupt:
        PROG.close(ok=False); PROG.say('[RED] interrupted'); return 130
    except Exception as e:
        PROG.close(ok=False)
        if PROG.mode == 'json': PROG.say(f'[RED] {type(e).__name__}: {e}')
        raise
    finally:
        PROG.close(ok=False)
        for k in os.environ.keys() - environ.keys(): del os.environ[k]
        os.environ.update(environ)


def cmd_port(a):
    from porter import pipeline
    offset = a.vercode_offset
    if offset is None:
        env = os.environ.get('NX2A_VERCODE_OFFSET', '').strip() or '0'
        try: offset = int(env)
        except ValueError: print(f'NX2A_VERCODE_OFFSET is not a number: {env}', file=sys.stderr); return 2
    if a.collection_product and (not a.program or not a.version or a.install or a.package or a.romfs_at is not None or a.romfs_push):
        print('--collection-product requires --program and -p v<N>, without install, package or external RomFS overrides', file=sys.stderr); return 2
    if a.self_contained and (a.romfs_at is not None or a.romfs_push):
        print('--romfs-at and --romfs-push are not supported by self-contained APK export; include the RomFS in the APK', file=sys.stderr); return 2
    if (a.romfs_at is not None or a.romfs_push) and not a.install:
        print('--romfs-at and --romfs-push are install options: add --install, or run porter install after the port', file=sys.stderr); return 2
    if a.romfs_at is not None or a.romfs_push:
        from porter import install
        from porter.upstream import BuildError
        try: install.romfs_target(a.romfs_at)   # a folder the app cannot read fails now, not after the shaders
        except BuildError as e: print(e, file=sys.stderr); return 2
    opts = pipeline.Options(folder=Path(a.folder), keys=Path(a.keys) if a.keys else None, firmware=Path(a.firmware) if a.firmware else None, out=Path(a.out) if a.out else None, version=a.version, language=a.language,
                                language_preferred=a.language_preferred,
                                app_name=a.app_name, app=a.app and not (a.self_contained or a.collection_product), self_contained=a.self_contained or a.collection_product, install=a.install, device=a.device, replace_signer=a.replace_signer, debug=a.debug, experimental=a.experimental, package=a.package, fps60=a.fps60, allow_damaged_media=a.allow_damaged_media, touch=a.touch, mt_replay=a.mt_replay, vulkan_driver=a.vulkan_driver,
                                vulkan_driver_dir=a.vulkan_driver_dir, shared_font=a.shared_font,
                                vercode_offset=offset, alias_headroom=a.alias_headroom, romfs_at=a.romfs_at, romfs_push=a.romfs_push, external_display=a.external_display, native_keyboard=a.native_keyboard, jobs=a.jobs, no_lsfg=a.no_lsfg, program=a.program, collection_product=a.collection_product)
    return _with_progress(a.progress, lambda: pipeline.emit_result(pipeline.Port(opts).run()))


def cmd_rebuild_runtime(a):
    from porter.runtime_update import ProfileDrift, rebuild
    def emit(message):
        if a.progress == 'json': print(json.dumps({'ev': 'say', 'msg': message}), flush=True)
        else: print(message, flush=True)
    try:
        if a.progress == 'json': print(json.dumps({'ev': 'stage', 'k': 1, 'n': 1, 'name': 'Update runtime'}), flush=True)
        result = rebuild(a.pack, no_lsfg=a.no_lsfg, jobs=a.jobs, allow_profile_drift=a.allow_profile_drift, emit=emit)
        if a.progress == 'json': print(json.dumps({'ev': 'result', **result}), flush=True)
        else: emit('Runtime updated: ' + result['data'])
        return 0
    except KeyboardInterrupt:
        emit('[RED] Runtime update cancelled. Check the game status before retrying.'); return 130
    except ProfileDrift as error:
        # 档案对不上：App 拿这条事件知道「玩家还可以用当前档案再来一次」
        if a.progress == 'json': print(json.dumps({'ev': 'profile-drift', 'msg': str(error)}), flush=True)
        else: emit('Port the game again from its original files, or use --allow-profile-drift to rebuild with the profile the game has now.')
        emit(f'[RED] {error}'); return 1
    except Exception as error:
        emit(f'[RED] {error}'); return 1


def cmd_install(a):
    from porter import config, datapack, install, toolchain
    from porter.upstream import BuildError, PROG
    def go():
        data = Path(a.data).resolve()
        apk = Path(a.apk) if a.apk else data.with_name(data.name.removesuffix('-data') + '.apk')
        PROG.plan(1)
        cfg = config.load()
        install.install(apk, data, toolchain.find_adb(cfg), a.device or cfg.get('device'), replace_signer=a.replace_signer, romfs_at=a.romfs_at, romfs_push=a.romfs_push)
    return _with_progress(a.progress, go)


def cmd_devices(a):
    from porter import config, toolchain
    from porter.adb import Adb, AdbError
    exe = toolchain.find_adb()
    if not exe: print('adb not found', file=sys.stderr); return 1
    try: rows = Adb(exe).devices()
    except AdbError as e: print(e, file=sys.stderr); return 1
    if a.json: _print_json([{'serial': s, 'state': st, 'info': d} for s, st, d in rows]); return 0
    for s, st, d in rows: print(f'{s}\t{st}\t{d}')
    if not rows: print('no device')
    return 0


def cmd_tools(a):
    from porter import fetch
    from porter.upstream import BuildError
    names = [{'ndk': 'Android NDK', 'dotnet': '.NET SDK', 'adb': 'adb'}[n.strip()] for n in a.only.split(',') if n.strip()] or None
    if a.download:
        def go():
            items = fetch.plan(names)
            if not items: fetch.PROG.say('nothing to download: every tool is there'); return
            for it in items: fetch.PROG.say(f'{it.name} {it.version} ({it.size / 2**20:,.0f} MB) from {it.url}, license: {it.license}')
            fetch.download(items)
        return _with_progress(a.progress, go)
    try: items = fetch.plan(names)
    except (BuildError, OSError) as e: print(f'cannot read the download lists: {e}', file=sys.stderr); return 1
    if a.json: _print_json([it.as_dict() for it in items]); return 0
    for it in items: print(f'{it.name:12} {it.version:16} {it.size / 2**20:8,.0f} MB  {it.url}\n{"":12} license: {it.license}')
    print('porter tools --download fetches them' if items else 'nothing to download: every tool is there')
    return 0


def cmd_config(a):
    from porter import config
    if a.key is None:
        for k, v in config.load().items(): print(f'{k:9} {v or "-":40}  {config.KEYS[k]}')
        print(f'({config.path()})'); return 0
    if a.value is None: print(config.load().get(a.key, '')); return 0
    try: config.set_value(a.key, a.value)
    except KeyError as e: print(e.args[0], file=sys.stderr); return 1
    return 0


def cmd_saves(a):
    import contextlib
    from porter import config, saves, toolchain
    from porter.upstream import BuildError
    try:
        with contextlib.redirect_stdout(sys.stderr if a.json else sys.stdout):   # with --json, stdout is the one JSON document (the GUI parses it whole)
            cfg = config.load(); adb = saves.connect(toolchain.find_adb(cfg), a.device or cfg.get('device'))
            if a.saves_cmd == 'apps': out = saves.apps(adb)
            else:
                pkg = saves.pick_app(adb, a.package)
                if a.saves_cmd == 'list': out = saves.listing(adb, pkg)
                elif a.saves_cmd == 'export': out = {'package': pkg, 'folder': str(saves.export(adb, pkg, Path(a.dest), a.name))}
                else: out = dict(saves.import_(adb, pkg, Path(a.src), a.name), package=pkg)
    except BuildError as e:
        if a.json: _print_json({'error': str(e)})
        else: print(e, file=sys.stderr)
        return 1
    if a.json: _print_json(out)
    elif a.saves_cmd == 'apps': print('\n'.join(out) or 'no ported game is installed')
    elif a.saves_cmd == 'list':
        import time
        for r in out: print(f'{time.strftime("%Y-%m-%d %H:%M", time.localtime(r["time"]))}  {r["name"]:32} {r["files"]:5} files {r["bytes"] / 2**20:9.2f} MB' + ('  (+ device save)' if r['device'] else ''))
        if not out: print(f'no save folders on the device ({saves.saves_folder(pkg)})')
    return 0


def cmd_driver(a):   # porter driver and porter host: the installed APK rebuilt without the game files
    import contextlib
    from porter import config, driver, host, paths, saves, toolchain
    from porter.upstream import BuildError
    try:
        with contextlib.redirect_stdout(sys.stderr if a.json else sys.stdout):   # with --json, stdout is the one JSON document
            cfg = config.load(); adb = saves.connect(toolchain.find_adb(cfg), a.device or cfg.get('device'))
            lock = adb.hold(paths.user_dir())   # they reinstall the APK: not while porter install runs on the device
            try:
                out = driver.swap(adb, saves.pick_app(adb, a.package), None if a.system else a.library) if a.cmd == 'driver' else \
                      host.update(adb, saves.pick_app(adb, a.package), a.jobs)
            finally:
                if lock: lock.close()
    except BuildError as e:
        if a.json: _print_json({'error': str(e)})
        else: print(e, file=sys.stderr)
        return 1
    if a.json: _print_json(out)
    return 0


def cmd_upgrade_apk(a):
    import signal
    import struct
    import subprocess
    import threading
    import zipfile
    from porter.upgrade_apk import upgrade, upgrade_game
    from porter.upstream import BuildError, PROG

    done = threading.Event()
    def cancel_when_requested():
        while not done.wait(0.2):
            if Path(a.cancel_file).is_file():
                os.killpg(os.getpgrp(), signal.SIGTERM)
                return

    def interrupt(*_):
        raise KeyboardInterrupt

    try:
        if a.cancel_file:
            # Only the upgrade and the compiler processes it starts share this session.
            os.setsid()
            signal.signal(signal.SIGTERM, interrupt)
            threading.Thread(target=cancel_when_requested, daemon=True).start()
        common = dict(data=a.data, key=a.key, jobs=a.jobs, no_lsfg=a.no_lsfg)
        if a.game_update:
            if not (a.base and a.package):
                raise BuildError('Choose the original base game dump and target APK package.')
            PROG.mode = 'lines'
            # The builder owns this staging directory. Use exactly the chosen patch,
            # even if the base dump's folder contains a different or newer update.
            output = upgrade_game(a.apk, a.out, package=a.package, version_floor=a.version_floor,
                patch=a.game_update, base=a.base, keys=a.keys, firmware=a.firmware,
                touch=a.touch, fps60=a.fps60, mt_replay=a.mt_replay,
                alias_headroom=a.alias_headroom, shared_font=a.shared_font, **common)
        else:
            output = upgrade(a.apk, a.out, debug=a.debug, **common)
        print(output, flush=True)
        return 0
    except KeyboardInterrupt:
        print('APK upgrade cancelled.', file=sys.stderr)
        return 130
    except (BuildError, OSError, ValueError, TypeError, KeyError, struct.error,
            subprocess.CalledProcessError, zipfile.BadZipFile) as e:
        print(f'APK upgrade failed: {e}', file=sys.stderr)
        cause = e
        while cause is not None:
            status = getattr(cause, 'returncode', 1)
            if status in (-1, -2, -9, -15):
                return 128 - status
            if status in (129, 130, 137, 143):
                return status
            cause = cause.__cause__
        return 1
    finally:
        done.set()
        if a.game_update:
            PROG.close(ok=False)


def main(argv):
    if hasattr(sys.stdout, 'reconfigure'): sys.stdout.reconfigure(encoding='utf-8', errors='replace')   # game names and progress bars on a Windows console
    a = _parser().parse_args(argv)
    return {'doctor': cmd_doctor, 'profiles': cmd_profiles, 'inspect': cmd_inspect, 'port': cmd_port, 'rebuild-runtime': cmd_rebuild_runtime, 'upgrade-apk': cmd_upgrade_apk, 'install': cmd_install, 'devices': cmd_devices, 'tools': cmd_tools, 'config': cmd_config, 'saves': cmd_saves, 'driver': cmd_driver, 'host': cmd_driver}[a.cmd](a)
