"""Standalone unlocked-mode integration contract (device behavior still needs validation)."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1] / "nxnative/dm"
class UnlockedRateTest(unittest.TestCase):
    def test_menu_cycles_and_persists(self):
        s = (ROOT / "android/front_android.c").read_text()
        self.assertIn("v == -1 || v == 30", s)
        self.assertIn("previous == 60) next = direction < 0 ? 40 : -1", s)
        self.assertIn("previous == -1) next = direction < 0 ? 60 : 30", s)
        self.assertIn("fps_mode=%d", s)
    def test_uncapped_engine_and_host(self):
        s = (ROOT / "host/hle_fpslock.c").read_text()
        self.assertIn("target == -1 ? 0.0f", s)
        self.assertIn("target == -1 ? 0u : target == 30", s)
        self.assertIn('if (unlocked && !dm_fps_lock_supported()) return;', s)
        self.assertIn("if (fixed == -1) return dm_present_period_adapt(0);", (ROOT / "gfx/nvn/hle_nvn.c").read_text())
        s = (ROOT / "android/perf_android.c").read_text()
        self.assertIn("if (fixed == -1) return 0;", s)
        adapt = s.split("static void adapt_frame(", 1)[1].split("\n}", 1)[0]
        self.assertIn("int fixed = dm_graphics_target_fps();", adapt)
        guard = adapt.split("if (fixed == -1 || fixed == 30 || fixed == 40 || fixed == 60 || !adaptive_enabled()) {", 1)[1].split("}", 2)
        # Compound-literal reset precedes the early return; no adaptive work may run.
        self.assertIn("g_rate_conflict=(dm_rate_conflict){0}", adapt)
        self.assertIn("return;", guard[1])
    def test_ui_and_fg(self):
        s = (ROOT / "android/gfx_vk_present.c").read_text()
        self.assertIn('dm_menu_rate() == -1) snprintf(value, sizeof value, "Unlocked")', s)
        self.assertIn("double fps = unlocked ? 0.0 : window_fps(wperiod, configured_fps);", s)
        self.assertIn("uncapped source rate; select a fixed FPS mode", (ROOT / "android/dm_framegen.c").read_text())
if __name__ == "__main__":
    unittest.main()
