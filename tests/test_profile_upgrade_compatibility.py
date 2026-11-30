"""Existing standalone APKs accept only certified inactive profile-schema additions."""
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from porter import host, profile_identity, runtime_update, upgrade_apk
from porter.paths import DM
from porter.upstream import BuildError


TITLE = '0100606026F12000'
PAIR = (b'#define DM_GAME_SHADER_KEY_SKIP_OFF 0x0\n',
        b'#define DM_GAME_SHADER_KEY_SKIP_LEN 0x0\n')


def digest(header):
    return hashlib.sha256(header).hexdigest()


class ProfileUpgradeCompatibility(unittest.TestCase):
    def setUp(self):
        self.registered = DM / 'games' / TITLE
        self.current = host.profile_header(TITLE)
        self.old = self.current
        for line in PAIR:
            self.assertEqual(self.old.count(line), 1)
            self.old = self.old.replace(line, b'')
        self.assertNotEqual(digest(self.current), digest(self.old))

    def test_registered_ffr_header_is_compatible_with_old_schema(self):
        with patch.object(runtime_update, 'profile_candidates', return_value=[self.registered]):
            self.assertEqual(runtime_update.find_profile(TITLE, digest(self.old)),
                             (self.registered, digest(self.current), True))
            self.assertEqual(runtime_update.find_profile(TITLE, digest(self.current)),
                             (self.registered, digest(self.current), True))
        host.check_profile('org.nx2a.finalfantasyresonance',
                           {'version': 'v65536', 'profile_h': digest(self.old)}, TITLE)

    def test_only_complete_inactive_schema_groups_can_be_removed(self):
        hashes = {h for _, h in profile_identity.older_hashes(self.current)}
        self.assertIn(digest(self.old), hashes)
        for line in PAIR:
            self.assertNotIn(digest(self.current.replace(line, b'')), hashes)
        earlier = self.old.replace(b'#define DM_GAME_FPS_CEILING 0\n', b'')
        self.assertIn(digest(earlier), hashes)
        for changed in (self.current.replace(PAIR[0], b'#define DM_GAME_SHADER_KEY_SKIP_OFF 0x30\n')
                                    .replace(PAIR[1], b'#define DM_GAME_SHADER_KEY_SKIP_LEN 0x4\n'),
                        self.current.replace(b'#define DM_GAME_MEM_ALIAS 0x118000000ull',
                                             b'#define DM_GAME_MEM_ALIAS 0x100000000ull'),
                        self.current + PAIR[0], self.current.replace(PAIR[1], b'')):
            self.assertNotEqual(changed, self.current)
            self.assertNotIn(digest(self.old), {h for _, h in profile_identity.older_hashes(changed)})
            with patch.object(runtime_update, 'profile_candidates', return_value=[self.registered]), \
                 patch.object(runtime_update, 'profile_header', return_value=changed):
                self.assertEqual(runtime_update.find_profile(TITLE, digest(self.old)), (None, None, True))

    def test_exact_workspace_identity_precedes_default_migration(self):
        exact = Path('original')
        with patch.object(runtime_update, 'profile_candidates', return_value=[self.registered, exact]), \
             patch.object(runtime_update, 'profile_header', side_effect=[self.current, self.old]):
            self.assertEqual(runtime_update.find_profile(TITLE, digest(self.old)),
                             (exact, digest(self.old), True))

    def run_upgrade(self, *, stale=(), wrong_build=False, original=None):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = {'title_id': TITLE, 'profile_h': digest(self.old) if original is None else original}
            initial = dict(manifest)
            calls = []
            real_run = subprocess.run

            def build_or_package(args, **kwargs):
                if 'header' in args:
                    return real_run(args, **kwargs)
                if '--out' in args:
                    calls.append('build')
                    env = kwargs['env']
                    self.assertEqual(env['DM_GAMES_DIR'], str(self.registered.parent))
                    output = Path(args[args.index('--out')+1])
                    header_dir = output / 'gen' / TITLE
                    header_dir.mkdir(parents=True)
                    real_run([sys.executable, str(DM/'games/game.py'), 'header',
                              TITLE, str(header_dir/'game_profile.h')], env=env, check=True)
                    if wrong_build:
                        (header_dir/'game_profile.h').write_bytes(self.current+b'// changed during build\n')
                    ident = b'\x7fELF\x02\x01\x01'.ljust(16, b'\0')
                    (output/'libdmhost.so').write_bytes(ident+struct.pack('<HH', 3, 183))
                else:
                    calls.append('package')
                    self.assertIn('--host', args)
                    self.assertIn('--dex', args)

            with (patch.dict(os.environ, {'NX2A_WORK': str(root/'work')}),
                  patch.object(runtime_update, 'profile_candidates', return_value=[self.registered]),
                  patch.object(upgrade_apk, 'metadata', return_value=(manifest, 'record', [])),
                  patch.object(upgrade_apk.signing, 'original_key', return_value=root/'key.json'),
                  patch.object(upgrade_apk.host, 'stale_sources', return_value=list(stale)),
                  patch.object(upgrade_apk.toolchain, 'find_ndk', return_value=(root, 'fixture')),
                  patch.object(upgrade_apk, 'activity_dex', return_value=root/'classes.dex'),
                  patch.object(upgrade_apk.subprocess, 'run', side_effect=build_or_package)):
                if stale:
                    with self.assertRaisesRegex(BuildError, 'Guest rewrite inputs changed'):
                        upgrade_apk.upgrade(root/'old.apk', root/'updated.apk')
                    self.assertEqual(calls, [])
                elif wrong_build:
                    with self.assertRaisesRegex(BuildError, 'selected compatible profile'):
                        upgrade_apk.upgrade(root/'old.apk', root/'updated.apk')
                    self.assertEqual(calls, ['build'])
                else:
                    self.assertEqual(upgrade_apk.upgrade(root/'old.apk', root/'updated.apk'), root/'updated.apk')
                    self.assertEqual(calls, ['build', 'package'])
            self.assertEqual(manifest, initial)

    def test_apk_upgrade_accepts_legacy_and_current_header_hashes(self):
        self.run_upgrade()
        self.run_upgrade(original=digest(self.current))

    def test_apk_upgrade_refuses_stale_guest_and_changed_compiler_header(self):
        self.run_upgrade(stale=('patch_nso.py',))
        self.run_upgrade(wrong_build=True)


if __name__ == '__main__':
    unittest.main()
