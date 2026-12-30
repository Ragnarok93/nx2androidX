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
    assert(vk_pace_timing_query_delay(53310000, hz120, 1) == 213240000);
    assert(vk_pace_timing_query_delay(60850000, hz90, 1) == 243400000);
    assert(vk_pace_timing_query_delay(88130000, hz120, 1) == 352520000);
    assert(vk_pace_timing_query_delay(88130000, hz60, 1) == 352520000);
    assert(vk_pace_timing_query_delay(52752734, hz120, 1) == 211010936);
    assert(vk_pace_timing_query_delay(650000000, hz120, 1) == 2000000000);
    assert(vk_pace_timing_query_delay(1, 0, 0) == hz60);
    assert(vk_pace_timing_query_delay(UINT64_MAX, UINT64_MAX, 1) == 2000000000);
    uint64_t refresh_at=100, feedback_at=900;
    vk_pace_timing_query_couple(200000,hz120,1000,&refresh_at,&feedback_at);
    assert(refresh_at==100 && feedback_at==900);
    vk_pace_timing_query_couple(52752734,hz120,800,&refresh_at,&feedback_at);
    assert(refresh_at==800 && feedback_at==900);
    vk_pace_timing_query_couple(650000000,hz120,2000001000,&refresh_at,&feedback_at);
    assert(refresh_at==2000001000 && feedback_at==2000001000);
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
        start = source.index("    if (!g_swap)", start)
        end = source.index("            VkRefreshCycleDurationGOOGLE rc;", start)
        block = source[start:end]
        reset_start = source.index("static void pace_reset(void) {")
        reset = source[reset_start:source.index("\n}", reset_start)+2]
        c = r"""
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#define VK_NULL_HANDLE 0
static struct {int has_dtiming;} V={1};
static int g_swap=1,g_pace_on=1;
static uint64_t g_pace_n,g_pace_poll_n,g_refresh_ns=8333333,g_refresh_query_at;
static uint64_t g_refresh_next_source,g_refresh_fast_until;
static _Atomic int g_refresh_voted;
static _Atomic uint64_t g_refresh_published;
static uint64_t g_feedback_query_at,g_native_fifo,g_pace_target,g_pace_ideal,g_pace_anchor;
static unsigned g_pace_anchor_first,g_pace_id,g_pace_last_fence,g_pace_source_recovery;
static unsigned refresh_calls;
static uint64_t g_committed_last_present_ns;
static uint64_t now=1000000000;
static uint64_t mono_ns(void){return now;}
static int vk_fg_images(void){return 2;}
""" + reset + r"""
static int display_poll(uint64_t source){(void)source;return 0;}
static void sample(void){
    uint64_t source = g_pace_poll_n;
""" + block + r"""
            ++refresh_calls;
            assert(!changed);
        }
    }
}
int main(void){
    (void)g_pace_poll_n; (void)vk_fg_images;
    // Three output IDs per source, at a phase that misses every multiple of 30.
    for(unsigned i=0;i<121;i++){g_pace_n=1+3*i;sample();}
    assert(refresh_calls==2);
    atomic_store(&g_refresh_voted,1);
    // A slow prior query defers the first vote probe. It should run as
    // soon as time permits, even if that source isn't a multiple of 30.
    g_refresh_query_at=now+5;
    for(unsigned i=121;i<126;i++){g_pace_n=1+3*i;sample();++now;}
    assert(refresh_calls==2 && g_refresh_next_source==124);
    sample();assert(refresh_calls==3 && g_refresh_next_source==156);
    for(unsigned i=127;i<=426;i++){g_pace_n=1+3*i;sample();++now;}
    assert(refresh_calls==13 && g_refresh_next_source==546 && g_refresh_fast_until==421);
    for(unsigned i=427;i<546;i++)sample();
    assert(refresh_calls==13);
    sample();assert(refresh_calls==14);
    // Another window vote still re-arms fast polling.
    atomic_store(&g_refresh_voted,1);
    sample();assert(g_refresh_next_source==550 && g_refresh_fast_until==847);
    g_swap=0;sample();assert(refresh_calls==14);
    // New swapchain retains the vote window and monotonic driver cooldown.
    g_feedback_query_at=now+100;
    uint64_t saved_refresh=g_refresh_query_at;
    pace_reset();
    assert(g_feedback_query_at==now+100 && g_refresh_query_at==saved_refresh);
    assert(g_refresh_fast_until==299 && !g_refresh_ns && !g_pace_poll_n);
    g_swap=1;sample();assert(refresh_calls==15 && g_refresh_next_source==30);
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
