"""Exercise the live ADPF boost gate with sampled Android thermal status."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class AdpfThermal(unittest.TestCase):
    def test_severe_status_and_confirmed_recovery(self):
        source = (Path(__file__).resolve().parents[1] /
                  'nxnative/dm/android/perf_android.c').read_text()
        start = source.index('static _Atomic int g_thermal_boost_blocked;')
        gate = source[start:source.index('// DM_GPU_TURBO', start)]
        code = '''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
''' + gate + '''
int main(void) {
    const int64_t second = 1000000000;
    dm_perf_thermal_sample(-1, second);
    assert(thermal_boost_allowed());
    dm_perf_thermal_sample(3, 2*second);
    assert(!thermal_boost_allowed());
    dm_perf_thermal_sample(1, 4*second);
    dm_perf_thermal_sample(1, 6*second);
    dm_perf_thermal_sample(-1, 8*second);
    dm_perf_thermal_sample(1, 10*second);
    dm_perf_thermal_sample(1, 12*second);
    assert(!thermal_boost_allowed());
    dm_perf_thermal_sample(2, 14*second);
    dm_perf_thermal_sample(0, 16*second);
    dm_perf_thermal_sample(0, 20*second);
    assert(!thermal_boost_allowed());
    dm_perf_thermal_sample(0, 22*second);
    assert(thermal_boost_allowed());
    dm_perf_thermal_sample(4, 24*second);
    assert(!thermal_boost_allowed());
}
'''
        with tempfile.TemporaryDirectory() as directory:
            src = Path(directory) / 'test.c'
            exe = src.with_suffix('')
            src.write_text(code)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', str(src),
                            '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_existing_boosts_release_and_retry_at_severe(self):
        android = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'
        source = (android / 'perf_android.c').read_text()
        start = source.index('static void gpu_turbo(void) {')
        turbo = source[start:source.index('void dm_perf_gpu_release', start)]
        code = '''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx_vk_turbo_need.h"
#include "gfx_vk_perf_vendor.h"
#include <stdatomic.h>
static _Atomic uint32_t g_perf_gpu_vendor;
#define LOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
static pthread_mutex_t g_turbo_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_turbo_on, g_turbo_dead, g_turbo_need_mode;
static int blocked, fail_release, calls;
static dm_turbo_need_state g_turbo_need;
static const char *mode = "need";
static int64_t g_gpu_mean = 18000000;
static int64_t perf_now(void) { return 1000000000; }
static int shown_late(void) { return 4; }
static int turbo_frame_held(void) { return 1; }
static int thermal_boost_allowed(void) { return !blocked; }
static int turbo_auto(int on) { (void)on; return 1; }
static const char *setting(const char *name) { assert(!strcmp(name,"DM_GPU_TURBO")); return mode; }
static int turbo_set(int want) { ++calls; return !want && fail_release; }
#define getenv setting
''' + turbo + '''
int main(void) {
    atomic_store(&g_perf_gpu_vendor,0x144d);
    gpu_turbo();assert(!g_turbo_on&&!calls);
    atomic_store(&g_perf_gpu_vendor,0x5143);
    gpu_turbo();
    assert(g_turbo_on && calls == 1);
    blocked = fail_release = 1;
    gpu_turbo();
    assert(g_turbo_on && !g_turbo_dead && calls == 2);
    fail_release = 0;
    gpu_turbo();
    assert(!g_turbo_on && calls == 3);
    mode = "auto";
    gpu_turbo();
    assert(!g_turbo_on && calls == 3);
    mode = "1";
    gpu_turbo();
    assert(g_turbo_on && calls == 4);
    mode = "auto";
    gpu_turbo();
    assert(!g_turbo_on && calls == 5);
    blocked = 0;
    gpu_turbo();
    assert(g_turbo_on && calls == 6);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            src = Path(directory) / 'test.c'
            exe = src.with_suffix('')
            src.write_text(code)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-I', str(android), str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

        start = source.index('static void replay_need(void) {')
        replay = source[start:source.index('void dm_perf_replay_thread', start)]
        self.assertIn('thermal_limited ? -policy.pinned : dm_replay_need_step', replay)
        self.assertIn('else target = original;', replay)
        self.assertLess(replay.index('sched_setaffinity'), replay.index('dm_replay_need_commit'))
