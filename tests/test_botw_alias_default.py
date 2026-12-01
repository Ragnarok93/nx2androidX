"""Unmeasured uncompressed-alias copies must not be enabled by the BOTW profile."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


class BotwAliasDefault(unittest.TestCase):
    def test_explicit_experimental_opt_in_required(self):
        profile = (ROOT/'nxnative/dm/games/01007EF00011E000/android.tsv').read_text()
        settings = [line.split('\t', 1)[1] for line in profile.splitlines()
                    if line.startswith('env\tDM_VK_UNCOMPRESSED_ALIAS=')]
        self.assertEqual(settings, ['DM_VK_UNCOMPRESSED_ALIAS=0'])
