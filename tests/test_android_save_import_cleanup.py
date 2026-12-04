"""Exercise the native import failure path with deterministic stack poisoning."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1] / "nxnative/dm/android/saves_android.c"

HARNESS = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
static const char *g_dir = "/archive", *g_save = "/save", *g_dev = "/save_device";
static int fail_at, copies, swaps, reported_error, device_present;
static int is_dir(const char *p) {
    if (!strcmp(p, "/archive/input")) return 1;
    if (!strcmp(p, "/archive/input.device")) return device_present;
    return 0;
}
static int has_entries(const char *p) { return 1; }
static int dm_saves_export(const char *s, char *n, int c, char *e, int ec) { return -ENOENT; }
static void rm_tree(const char *p) {
    // The import may remove staging paths, never an uninitialized or live save path.
    assert(p[0] == '/');
    assert(!strcmp(p, "/save.import") || !strcmp(p, "/save_device.import"));
}
static int copy_tree(const char *s, const char *d, long *f, long long *b, char *e, int ec) {
    return ++copies == fail_at ? -ENOSPC : 0;
}
static int swap_in(const char *s, const char *d) { ++swaps; return 0; }
static void result(const char *r, const char *fmt, ...) {
    reported_error = !strncmp(fmt, "result=error", 12);
}
'''
MAIN = r'''
int main(void) {
    for (device_present = 0; device_present <= 1; ++device_present) {
        for (fail_at = 1; fail_at <= 1 + device_present; ++fail_at) {
            copies = swaps = reported_error = 0;
            import_apply("input", "test");
            assert(copies == fail_at);
            assert(swaps == 0);
            assert(reported_error);
        }
    }
    return 0;
}
'''


class SaveImportCleanup(unittest.TestCase):
    def test_failed_copy_never_cleans_an_uninitialized_path_or_swaps_live_saves(self):
        cc = shutil.which("clang") or shutil.which("gcc")
        if not cc:
            self.skipTest("C compiler unavailable")
        source = SOURCE.read_text(encoding="utf-8")
        function = source[source.index("static void import_apply("):source.index("static int read_request(")]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            c = root / "import.c"
            exe = root / "import"
            c.write_text(HARNESS + function + MAIN, encoding="utf-8")
            subprocess.run([cc, "-std=c11", "-O0", "-ftrivial-auto-var-init=pattern", str(c), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
