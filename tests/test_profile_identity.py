"""Historical profile fingerprints must accept inactive defaults only."""
import hashlib
import unittest
from porter.profile_identity import older_hashes

BASE = b'#define A 1\n'
TEX = b'#define DM_GAME_TEX_CPU_UNCACHED 0\n'
FPS = b'#define DM_GAME_FPS_CEILING 0\n'
OFF = b'#define DM_GAME_SHADER_KEY_SKIP_OFF 0x0\n'
LEN = b'#define DM_GAME_SHADER_KEY_SKIP_LEN 0x0\n'


def hashes(header):
    return [h for _, h in older_hashes(header)]


def sha(header):
    return hashlib.sha256(header).hexdigest()


class HistoricalProfileIdentity(unittest.TestCase):
    def test_older_schema_without_newest_group(self):
        self.assertEqual(hashes(BASE + TEX + FPS), [sha(BASE + TEX), sha(BASE)])
        self.assertEqual(hashes(BASE + TEX), [sha(BASE)])

    def test_current_schema(self):
        self.assertEqual(hashes(BASE + TEX + FPS + OFF + LEN),
                         [sha(BASE + TEX + FPS), sha(BASE + TEX), sha(BASE)])

    def test_partial_group_blocks_migration(self):
        for partial in (OFF, LEN):
            self.assertEqual(hashes(BASE + TEX + FPS + partial), [])

    def test_active_group_blocks_migration(self):
        for active in (FPS.replace(b' 0', b' 30'), FPS + OFF.replace(b'0x0', b'0x4') + LEN):
            self.assertEqual(hashes(BASE + TEX + active), [])

    def test_duplicate_or_conflicting_define_blocks_migration(self):
        for duplicate in (FPS, FPS.replace(b' 0', b' 30')):
            self.assertEqual(hashes(BASE + TEX + FPS + duplicate), [])
