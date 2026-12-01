"""Host regression test of the actual standalone save layout resolver."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
JAVA = ROOT / "nxnative/dm/android/java/org/nx2a"
HARNESS = ROOT / "tests/java/SaveArchiveLayoutTest.java"


class EdenSaveLayoutTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("javac") and shutil.which("java"), "Java toolchain required")
    def test_eden_and_legacy_save_layouts(self):
        with tempfile.TemporaryDirectory() as out:
            subprocess.run(["javac", "-source", "8", "-target", "8", "-d", out,
                            str(JAVA / "SaveArchiveLayout.java"), str(HARNESS)], check=True)
            subprocess.run(["java", "-cp", out, "org.nx2a.SaveArchiveLayoutTest"], check=True)

    def test_standalone_import_uses_compiled_title_and_native_staging(self):
        save = (JAVA / "SaveDocuments.java").read_text()
        activity = (JAVA / "GameActivity.java").read_text()
        front = (ROOT / "nxnative/dm/android/front_android.c").read_text()
        self.assertIn("SaveArchiveLayout.resolve(temp, GameActivity.saveTitleId())", save)
        self.assertIn("static native String saveTitleId();", activity)
        self.assertIn("Java_org_nx2a_GameActivity_saveTitleId", front)
        self.assertIn("NewStringUTF(E, DM_GAME_ID)", front)
        self.assertIn("saveImportStage(name)", save)
        self.assertLess(save.index("SaveArchiveLayout.resolve"), save.index("saveImportStage(name)"))
