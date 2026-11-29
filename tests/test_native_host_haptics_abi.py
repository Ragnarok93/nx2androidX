"""Native game host ABI regression checks (Android linker crash).

DropBox reported the exported game's libdmhost.so failed to load:
'cannot locate symbol dm_haptics_android_device'. The host's standalone
front-end still called the previous one-player ABI, while the Android
backend only defined dm_haptics_android_device_player(player, device).

These checks run even when a complete NDK game rebuild is unavailable.
Full game exports additionally fail at link time on ANY unresolved symbol.
"""
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative" / "dm" / "android"


class NativeHostHapticsAbiTests(unittest.TestCase):
    def test_standalone_front_uses_current_haptics_backend_abi(self):
        front = (ANDROID / "front_android.c").read_text(encoding="utf-8")
        backend = (ANDROID / "haptics_android.c").read_text(encoding="utf-8")
        self.assertRegex(
            backend,
            r"\bvoid\s+dm_haptics_android_device_player\s*\(\s*int\s+player\s*,\s*int\s+id\s*\)",
        )
        self.assertNotRegex(front, r"\bdm_haptics_android_device\s*\(")
        self.assertEqual(
            len(re.findall(r"\bdm_haptics_android_device_player\s*\(\s*0\s*,", front)),
            4,
            "single-player standalone host must route every controller change to player 0",
        )
        self.assertIn("dm_pad_players(1)", front)

    def test_shared_host_linker_rejects_undefined_symbols(self):
        build = (ANDROID / "build.py").read_text(encoding="utf-8")
        self.assertIn("'-Wl,--no-undefined'", build)
        self.assertIn("[CC] + CC_EXTRA + LDFLAGS + ['-shared', '-Wl,-soname,libdmhost.so'", build)
        self.assertIn("[CC] + CC_EXTRA + LDFLAGS + ['-shared', '-Wl,-soname,libdmplay.so'", build)

    def test_phone_export_still_builds_and_links_standalone_native_library(self):
        # Exercise the real host stage, not a particular spelling of its
        # ternary expression. Only the external NDK command is simulated.
        from tempfile import TemporaryDirectory
        from types import SimpleNamespace
        from unittest.mock import patch
        from porter import pipeline

        for app, product, mode, library in (
            (False, False, '--lib', 'libdmhost.so'),
            (True, False, '--play', 'libdmplay.so'),
            (False, True, '--play', 'libdmplay.so'),
        ):
            with self.subTest(app=app, collection_product=product), TemporaryDirectory() as tmp:
                root = Path(tmp)
                state = SimpleNamespace(
                    o=SimpleNamespace(app=app, collection_product=product, debug=False,
                                      jobs=1, no_lsfg=False),
                    aw=root / 'android', tools={'ndk': root / 'ndk'},
                    g=SimpleNamespace(id='0100000000AAA000'), logs=root / 'logs', env={})

                def build(args, log, **kwargs):
                    self.assertIn(mode, args)
                    self.assertNotIn('--play' if mode == '--lib' else '--lib', args)
                    out = args[args.index('--out') + 1]
                    gen = out / 'gen' / state.g.id
                    gen.mkdir(parents=True)
                    (gen / 'game_profile.h').write_text('test profile', encoding='utf-8')
                    (out / library).write_bytes(b'fixture native library')

                with patch.object(pipeline.nsp, 'run', side_effect=build) as run, \
                     patch.object(pipeline, 'prebuilt_loader', return_value=True), \
                     patch.object(pipeline, 'PROG'):
                    pipeline.Port.host(state)
                run.assert_called_once()
                self.assertEqual(state.so.name, library)
                self.assertTrue(state.so.is_file())
                self.assertEqual(state.so.parent.name, 'host-collection' if product else 'host')
                self.assertRegex(state.profile_h, r'^[0-9a-f]{64}


if __name__ == "__main__":
    unittest.main()
)


if __name__ == "__main__":
    unittest.main()
