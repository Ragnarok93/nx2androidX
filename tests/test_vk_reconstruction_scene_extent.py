"""Check reconstruction admission for independently rounded scene dimensions."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative/dm/android"


class ReconstructionSceneExtent(unittest.TestCase):
    def test_rounded_extent_is_supported_without_accepting_crop(self):
        c = r"""
#include <assert.h>
#include "spatial_upscaler.h"

int main(void) {
    assert(spatial_guest_enlargement(1384, 780, 1728, 972));
    assert(spatial_guest_enlargement(1728, 972, 1920, 1080));
    assert(spatial_guest_enlargement(1280, 720, 1920, 1080));
    assert(!spatial_guest_enlargement(1920, 1080, 1920, 1080));
    assert(!spatial_guest_enlargement(1920, 960, 1920, 1080));
    assert(!spatial_guest_enlargement(1384, 768, 1728, 972));
    assert(!spatial_guest_enlargement(1740, 780, 1728, 972));
    assert(!spatial_guest_enlargement(0, 780, 1728, 972));
    assert(!spatial_guest_enlargement(1384, 0, 1728, 972));
    assert(!spatial_guest_enlargement(1, 1, UINT64_MAX, UINT64_MAX));
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "scene_extent.c"
            executable = source.with_suffix("")
            source.write_text(c)
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=undefined", "-I", str(ANDROID),
                 str(source), "-o", str(executable)],
                check=True,
            )
            subprocess.run([str(executable)], check=True, timeout=10)
