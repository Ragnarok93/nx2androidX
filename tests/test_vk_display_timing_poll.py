"""Verify that slow display-timing queries have a bounded retry delay."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative/dm/android"


class DisplayTimingPoll(unittest.TestCase):
    def test_feedback_cooldown(self):
        c = r"""
#include <assert.h>
#include "gfx_vk_pace_policy.h"

int main(void) {
    const uint64_t hz120 = 8333333, hz90 = 11111111, hz60 = 16666667;
    assert(vk_pace_timing_query_delay(200000, hz120, 1) == 0);
    assert(vk_pace_timing_query_delay(200000, hz60, 0) == hz60);
    assert(vk_pace_timing_query_delay(53310000, hz120, 1) == 53310000);
    assert(vk_pace_timing_query_delay(60850000, hz90, 1) == 60850000);
    assert(vk_pace_timing_query_delay(88130000, hz120, 1) == 8 * hz120);
    assert(vk_pace_timing_query_delay(88130000, hz60, 1) == 88130000);
    assert(vk_pace_timing_query_delay(1, 0, 0) == hz60);
    assert(vk_pace_timing_query_delay(UINT64_MAX, UINT64_MAX, 1) == 8 * hz60);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "timing_poll.c"
            binary = source.with_suffix("")
            source.write_text(c)
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=undefined", "-I", str(ANDROID),
                 str(source), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True, timeout=10)
