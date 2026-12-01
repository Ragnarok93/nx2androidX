"""TOTK observed startup compute keys must match the shipped shader map."""
from pathlib import Path
import unittest

PROFILE = Path(__file__).resolve().parents[1] / 'nxnative/dm/games/0100F2C0115B6000'
# First 16 compute observations, Peanuts Native eb40bc6b, manifest blob
# 4e268f1a5ac8c57f269a8bc8453fa9edc4c51a74. The remaining 27 are not
# presumed to be startup variants; Vulkan history observes them on demand.
OBSERVED = ('52fe86139d69346d', 'db0984679ece41d3', 'b84a3b43bb16e437',
            '8f954e655dadd232', '6b8215ab56fd3050', '5b134642b7c789b2',
            '6258b3e6a2a6dbf2', 'c7830fac6bbcb5b7', 'c199422cb8abb29d',
            'c4d0ceb521cae81c', '0e387987e6f4992c', 'fd06fe9fe642921a',
            '1df991d98c87f43f', '583d02f7e39c31a6', 'ddd612c6bf4f1eb6',
            '3c8e9ba061067c07')


class TotkComputeSeeds(unittest.TestCase):
    def test_bounded_seed_order_and_shader_stage(self):
        profile = (PROFILE / 'android.tsv').read_text().splitlines()
        rows = [line.partition('=')[2] for line in profile
                if line.startswith('env\tDM_VK_COMPUTE_WARM_SEEDS=')]
        self.assertEqual(len(rows), 1)
        seeds = rows[0].split(',')
        self.assertEqual(seeds, [key + ':0:0' for key in OBSERVED])
        self.assertEqual(len(set(seeds)), 16)
        stages = {cols[3]: cols[2] for line in (PROFILE / 'shader_map.tsv').read_text().splitlines()
                  if not line.startswith('#') and len(cols := line.split('\t', 4)) == 5}
        self.assertTrue(all(stages.get(key) == 'compute' for key in OBSERVED))
        # History admission is triggered by the seed list; do not opt out of it.
        self.assertNotIn('env\tDM_VK_COMPUTE_WARM_HISTORY=0', profile)
