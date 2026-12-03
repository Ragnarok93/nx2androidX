"""Source-level regression checks; Android device tests still required."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1] / "nxnative/dm/android"

class StandaloneDriverCatalogueTests(unittest.TestCase):
    def setUp(self):
        self.java = (ROOT / "java/org/nx2a/DriverDocuments.java").read_text()
        self.gfx = (ROOT / "gfx_vk_present.c").read_text()

    def test_driver_dialog_uses_shared_game_ui(self):
        self.assertIn("M3_PRIMARY[4] = {169, 202, 255, 255}", self.gfx)
        self.assertIn('ui.page("Vulkan driver"', self.java)
        self.assertIn("ui.dialog(panel, true)", self.java)
        self.assertNotIn("new AlertDialog.Builder", self.java)

    def test_native_action_palette_meets_text_contrast(self):
        def luminance(role):
            match = re.search(rf"{role}\[4\] = \{{(\d+), (\d+), (\d+), 255\}}", self.gfx)
            self.assertIsNotNone(match, role)
            rgb = [int(value) / 255 for value in match.groups()]
            linear = [value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4
                      for value in rgb]
            return sum(value * weight for value, weight in zip(linear, (0.2126, 0.7152, 0.0722)))

        for text, background in (("M3_ON_PRIMARY", "M3_PRIMARY"),
                                 ("M3_ON_SECONDARY", "M3_SECONDARY"),
                                 ("M3_PRIMARY", "M3_CONTAINER")):
            with self.subTest(text=text, background=background):
                low, high = sorted((luminance(text), luminance(background)))
                self.assertGreaterEqual((high + 0.05) / (low + 0.05), 4.5)

    def test_import_publishes_catalogue_before_selection(self):
        src = self.java.split("boolean onResult(", 1)[1].split("private void complete(", 1)[0]
        self.assertIn('new File(root, ".partial-" + id)', src)
        self.assertLess(src.index("writeEntry(stage, library, display)"), src.index("stage.renameTo(target)"))
        self.assertLess(src.index("stage.renameTo(target)"), src.index('commit("drivers/" + id'))
        self.assertIn("if (!committed && stage != null)", src)

    def test_bootstrap_routes_incomplete_and_failed_choices_separately(self):
        bootstrap = (ROOT / "java/org/nx2a/BootstrapActivity.java").read_text()
        self.assertIn("DriverSelection.read(this, true)", bootstrap)
        self.assertIn("if (state.incomplete()) showSetup();", bootstrap)
        self.assertIn("else if (problem != null) showRecovery(problem);", bootstrap)
        self.assertIn("else startGame(dataPath);", bootstrap)
        self.assertIn("driverDocuments.onResult(requestCode, resultCode, data)", bootstrap)
        self.assertIn("driverDocuments.isBusy()", bootstrap.split("private void startGame(", 1)[1])
        self.assertIn("private final Activity activity;", self.java)
        self.assertIn("GameActivity.activeVulkanDriver()", self.java)

    def test_old_packages_and_system_remain_selectable(self):
        self.assertIn("private List<DriverEntry> installed(", self.java)
        self.assertIn('current.startsWith(prefix)', self.java)
        self.assertIn('meta.optString("libraryName")', self.java)
        self.assertIn('new DriverEntry(DriverSelection.SYSTEM, "System Vulkan")', self.java)
        self.assertIn("select(selected[0])", self.java)
        self.assertIn("new RadioGroup(activity)", self.java)

if __name__ == "__main__":
    unittest.main()
