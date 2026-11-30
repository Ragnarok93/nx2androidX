"""Exercise the production replay submit accounting with known CPU intervals."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class ReplaySubmitTiming(unittest.TestCase):
    def test_stage_totals_and_window_reset(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_submit_timing.h"
int main(void) {
    vk_submit_timing stats={0};
    vk_submit_timing_add(&stats,100,130,200,2);
    vk_submit_timing_add(&stats,300,305,310,1);
    vk_submit_timing_add(&stats,500,499,600,99);
    vk_submit_timing_add(&stats,500,550,540,99);
    assert(stats.calls==2&&stats.cbs==3&&stats.lock_ns==35&&stats.driver_ns==75);
    assert(stats.max_lock_ns==30&&stats.max_driver_ns==70);
    vk_submit_timing snapshot=vk_submit_timing_take(&stats);
    assert(snapshot.calls==2&&snapshot.driver_ns==75&&stats.calls==0&&stats.max_driver_ns==0);
    vk_submit_timing_add(&stats,0,0,0,0);
    assert(stats.calls==1&&stats.cbs==0&&!stats.lock_ns&&!stats.driver_ns);
    puts("queue timing accounting PASS");
}
'''
        android = ROOT / 'nxnative/dm/android'
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 'submit.c'
            c.write_text(code)
            exe = c.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(android),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
