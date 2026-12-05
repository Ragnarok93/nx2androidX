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
enum { ATHERMAL_STATUS_LIGHT = 1, ATHERMAL_STATUS_SEVERE = 3 };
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
