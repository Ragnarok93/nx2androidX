"""Staged guest replay is optional and never records before all preflight succeeds."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class GuestStagedIntegration(unittest.TestCase):
    def test_submission_order(self):
        s=(A/"gfx_vk_exec.c").read_text()
        record=s.split("static VkDescriptorSet guest_staged_record(",1)[1].split("\n}",1)[0]
        self.assertLess(record.index("dm_recon_pressure_critical"),record.index("vk_alloc_set("))
        self.assertLess(record.index("vk_alloc_set("),record.index("vk_replay_easu_pass_record("))
        self.assertLess(record.index("vk_replay_easu_pass_record("),record.index("guest_easu.pending=1"))
        self.assertIn("S.bound_pipe=VK_NULL_HANDLE;",record)
        self.assertIn("g_bc_stale=1;",record)
        self.assertIn("budget>32*DM_RECON_MIB",record)
        self.assertNotIn("vkWait",record)
        submit=s.split("static void guest_staged_submitted(",1)[1].split("\n}",1)[0]
        self.assertIn("vk_replay_easu_pass_finish(guest_easu.pass,guest_easu.slot,accepted,fence)",submit)
        self.assertNotIn("drawn",submit)
        self.assertIn("guest_staged_submitted(accepted,fence);",s)
        self.assertIn("if (source_ticket) guest_staged_source_trim();",s)
    def test_opt_in_and_fallback(self):
        s=(A/"gfx_vk_exec.c").read_text()
        self.assertIn('getenv("DM_VK_GUEST_STAGED_FSR")',s)
        self.assertIn('enabled = value && !strcmp(value,"1");',s)
        admission=s.split("static int guest_staged_admit(",1)[1].split("\n}",1)[0]
        for guard in ("dm_fsr_sharpness()<=0","guest_easu.pending","guest_easu.ticket==g_tex_frame+1",
                      "!g_guest_scene.image","S.pass_open!=2","P_ri.layerCount!=1","sc.extent.width!=ow.width"):
            self.assertIn(guard,admission)
        draw=s.split("if (!p && k.guest_filter==SP_FSR1 && defer_pass && guest_staged_admit())",1)[1]
        self.assertLess(draw.index("graphics_pipeline(&k,guest_layout)"),draw.index("guest_staged_record(cb)"))
        self.assertLess(draw.index("k.guest_filter=SP_FSR1;"),draw.index("if (!p) {"))
        self.assertLess(draw.index("guest_staged_record(cb)"),draw.index("pass_commit()"))
        header=(A/"spatial_upscaler.h").read_text()
        self.assertIn("mode==SP_GUEST_STAGED_FSR?SP_FSR1:mode",header)
