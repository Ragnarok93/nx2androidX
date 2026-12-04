"""Regression coverage for adaptive builder navigation and safe drawing insets."""
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "android/app/src/main"
KOTLIN = APP / "java/com/nx/android"


class PortraitShellHeaderTests(unittest.TestCase):
    def test_adaptive_navigation_uses_one_destination_list(self):
        source = (KOTLIN / "app/AppRoot.kt").read_text()
        self.assertIn("WindowInsets.safeDrawing", source)
        self.assertIn("WideNavigationRailItem(", source)
        self.assertIn("ShortNavigationBarItem(", source)
        self.assertEqual(source.count("Tab.entries.forEach"), 2)
        self.assertIn("TopAppBar(", source)
        self.assertNotIn("LargeTopAppBar(", source)
        self.assertNotIn("nestedScroll(", source)
        self.assertIn("LocalBuilderBottomPadding provides bottomPadding", source)
        self.assertIn("Brush.verticalGradient", source)
        self.assertIn("Icons.Outlined.Build", source)
        for destination in ("BUILD", "UPGRADE", "SETTINGS", "DEBUG"):
            self.assertIn(f"Tab.{destination}", source)

    def test_settings_is_scrollable_without_an_inner_rail(self):
        source = (KOTLIN / "feature/settings/SettingsScreen.kt").read_text()
        components = (KOTLIN / "core/ui/components/BuilderComponents.kt").read_text()
        self.assertIn("BuilderPage {", source)
        self.assertIn(".verticalScroll(rememberPageScroll())", components)
        self.assertIn("Modifier.fillMaxSize().clipToBounds()", components)
        self.assertNotIn("NavigationRail", source)

    def test_update_progress_has_a_separate_page_with_optional_logs(self):
        source = (KOTLIN / "feature/upgrade/UpgradeScreen.kt").read_text()
        active_page = source.index("if (runtime.apkUpgrade && runtime.running)")
        selection_form = source.index("Section(stringResource(R.string.builder_existing_port))")
        self.assertIn("BuilderPage { UpgradeStatus(runtime, actions) }", source[active_page:selection_form])
        self.assertIn("ContainedLoadingIndicator(", source)
        self.assertIn("if (logExpanded && runtime.apkLog.isNotEmpty())", source)
        for action in ("onCancelUpgrade", "onInstallUpgrade", "onExportUpgrade"):
            self.assertIn(f"onClick = actions.{action}", source)

    def test_builder_entry_points_exclude_legacy_gameplay(self):
        source = (KOTLIN / "MainActivity.kt").read_text()
        self.assertIn("enableEdgeToEdge()", source)
        for entry in ("dispatchKeyEvent", "onGenericMotionEvent", "GameActivity", "checkQuietly"):
            self.assertNotIn(entry, source)
        ns = "{http://schemas.android.com/apk/res/android}"
        activities = ET.parse(APP / "AndroidManifest.xml").findall("./application/activity")
        self.assertEqual([node.get(ns + "name") for node in activities], [".MainActivity"])


if __name__ == "__main__":
    unittest.main()
