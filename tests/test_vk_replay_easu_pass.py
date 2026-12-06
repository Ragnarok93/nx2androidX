"""Guard the standalone EASU recording contract while guest substitution remains disabled."""
from pathlib import Path
import unittest

ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class ReplayEasuPass(unittest.TestCase):
    def test_record_and_fallback_contract(self):
        s=(A/"gfx_vk_gsr2.c").read_text()
        body=s.split("int vk_replay_easu_pass_record(",1)[1].split("\n}",1)[0]
        self.assertIn("if (critical) { vk_replay_easu_pool_trim",body)
        self.assertLess(body.index("vk_replay_easu_pool_acquire("),body.index("vkUpdateDescriptorSets("))
        self.assertLess(body.index("easu_pass_setup("),body.index("vkCmdBeginRendering("))
        self.assertLess(body.index("vk_replay_easu_pool_finish(pass->pool, index, 0, 0)"),body.index("vkCmdBeginRendering("))
        self.assertLess(body.index("vkCmdBeginRendering("),body.index("vkCmdDraw("))
        self.assertLess(body.index("vkCmdEndRendering("),body.index("VkImageMemoryBarrier to_sample"))
        self.assertIn("VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT",body)
        self.assertIn("VK_ACCESS_SHADER_READ_BIT",body)
        self.assertIn("target.layout = VK_IMAGE_LAYOUT_GENERAL;",body)
        self.assertNotIn("vkWait",body)
        self.assertNotIn("vk_replay_easu_pass_record(",(A/"gfx_vk_exec.c").read_text())
    def test_canonical_shader_and_probe(self):
        shader=(A/"shaders/fsr_easu.frag").read_text()
        self.assertIn("const bool guestGrid = false",shader)
        guest=shader.split("if (guestGrid) {",1)[1].split("return;",1)[0]
        self.assertIn("fma(uv, size, vec2(-0.5))",guest)
        self.assertIn("FsrEasuF(rgb, AU2(0)",guest)
        self.assertIn("roundEven(clamp(rgb, 0.0, 1.0) * 255.0) / 255.0, 0.0",guest)
        self.assertIn("FsrEasuF(rgb, AU2(gl_FragCoord.xy)",shader)
        probe=(ROOT/"tests/vk_gsr2_probe.inc").read_text()
        self.assertIn("check_easu_pass();",probe)
        self.assertIn("spatial_draw(test_cb,SP_RCAS",probe)
