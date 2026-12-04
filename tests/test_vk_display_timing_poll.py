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

    def test_source_poll_cadence_is_independent_of_generated_output_count(self):
        source = (ANDROID / "gfx_vk_present.c").read_text()
        start = source.index("static void pace_poll(uint64_t source) {")
        start = source.index("    if (!V.has_dtiming", start)
        end = source.index("            VkRefreshCycleDurationGOOGLE rc;", start)
        block = source[start:end]
        c = r"""
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
static struct {int has_dtiming;} V={1};
static int g_swap=1,g_pace_on=1;
static uint64_t g_pace_n,g_pace_poll_n,g_refresh_ns=8333333,g_refresh_query_at;
static _Atomic int g_refresh_polls;
static unsigned refresh_calls;
static uint64_t mono_ns(void){return 1000000000;}
static int vk_fg_images(void){return 2;}
static void sample(void){
""" + block + r"""
            ++refresh_calls;
        }
    }
}
int main(void){
    (void)g_pace_poll_n; (void)vk_fg_images;
    // Three output IDs per source, at a phase that misses every multiple of 30.
    for(unsigned i=0;i<121;i++){g_pace_n=1+3*i;sample();}
    assert(refresh_calls==2);
    g_refresh_polls=4;
    for(unsigned i=121;i<241;i++){g_pace_n=1+3*i;sample();}
    assert(refresh_calls==6 && g_refresh_polls==1);
    g_swap=0;sample();assert(refresh_calls==6);
}
"""
        with tempfile.TemporaryDirectory() as temp:
            src = Path(temp) / "source_poll.c"
            exe = src.with_suffix("")
            src.write_text(c)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=undefined", "-fno-sanitize-recover=all",
                            str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
