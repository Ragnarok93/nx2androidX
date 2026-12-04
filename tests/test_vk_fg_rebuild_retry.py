"""Prevent repeated LSFG allocation attempts as the input graph changes."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative/dm/android"


class FrameGenerationRebuildRetry(unittest.TestCase):
    def test_failed_geometry_blocks_churn_and_allows_one_smaller_probe(self):
        c = r"""
#include <assert.h>
#include "gfx_vk_fg_flow.h"

int main(void) {
    dm_fg_rebuild_retry retry = {0};
    assert(dm_fg_rebuild_try(&retry, 1.0, 1920, 1080, 75));
    dm_fg_rebuild_failed(&retry, 1.0, 1920, 1080, 75);
    for (int i = 0; i < 100; ++i) {
        double now = 1.0 + i / 60.0;
        assert(!dm_fg_rebuild_try(&retry, now, 1920, 1080, 75));
        assert(!dm_fg_rebuild_try(&retry, now, 1080, 1920, 75));
        assert(!dm_fg_rebuild_try(&retry, now, 1280, 720, 100));
    }
    assert(dm_fg_rebuild_try(&retry, 2.8, 1280, 720, 75));
    /* Success at 720p cannot reopen the failed 1080p allocation. */
    assert(!dm_fg_rebuild_try(&retry, 2.9, 1920, 1080, 75));
    assert(!dm_fg_rebuild_try(&retry, 2.9, 640, 480, 25));
    assert(dm_fg_rebuild_try(&retry, 3.0, 1920, 1080, 75));
    dm_fg_rebuild_failed(&retry, 3.0, 1920, 1080, 75);
    assert(dm_fg_rebuild_try(&retry, 3.1, 1920, 1080, 50));
    dm_fg_rebuild_failed(&retry, 3.1, 1920, 1080, 50);
    assert(!dm_fg_rebuild_try(&retry, 3.2, 1280, 720, 25));
    assert(dm_fg_rebuild_try(&retry, 5.2, 1280, 720, 25));
    return 0;
}
"""
        replay = (ANDROID / "dm_framegen.c").read_text()
        self.assertLess(replay.index("dm_fg_rebuild_try(&F.rebuild_retry"),
                        replay.index("int rebuilt = retry ? rebuild(e, flow)"))
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "rebuild_retry.c"
            executable = source.with_suffix("")
            source.write_text(c)
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=undefined", "-I", str(ANDROID),
                 str(source), "-o", str(executable)],
                check=True,
            )
            subprocess.run([str(executable)], check=True, timeout=10)
