"""The fused/staged comparison must run without external guest shader files."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]

class EasuEquivalenceProbe(unittest.TestCase):
    def test_standard_vulkan_probe_includes_guest_grid(self):
        runner = (ROOT/"tests/run_vk_spatial_upscaler.py").read_text()
        self.assertIn('shaders.append(ROOT / "tests/guest_grid.vert")', runner)
        host = (ROOT/"tests/vk_spatial_upscaler.c").read_text()
        self.assertIn('#include "vk_easu_equivalence.inc"',host)
        self.assertIn("check_temporal();\n    check_easu_equivalence();",host)
        probe = (ROOT/"tests/vk_easu_equivalence.inc").read_text()
        for contract in ("guest_spatial_frag_spv","guest_temporal_frag_spv","vk_replay_easu_pass_record(",
                         "assert(max_error<=2)","assert(!memcmp(reference,mapped,sizeof reference))",
                         "assert(reference[i+3]==0&&mapped[i+3]==0)"):
            self.assertIn(contract,probe)
