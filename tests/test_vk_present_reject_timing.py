"""Keep failed fence/acquire timing separate from completed WSI calls."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PresentRejectTiming(unittest.TestCase):
    def test_rejection_windows(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_present_cpu_timing.h"
int main(void) {
    vk_present_reject_timing f={0}, a={0};
    assert(vk_present_reject_add(&f,600,10,20,2,1));
    assert(vk_present_reject_add(&f,600,30,50,-4,1));
    assert(vk_present_reject_add(&a,601,100,200,2,2));
    assert(!vk_present_reject_add(&a,0,1,2,2,1));
    assert(!vk_present_reject_add(&a,599,1,2,2,1));
    assert(!vk_present_reject_add(&a,602,20,10,2,1));
    assert(!vk_present_reject_add(&a,602,10,20,2,0));
    assert(f.first==600&&f.last==600&&f.calls==2&&f.attempts==2);
    assert(f.ns==30&&f.max_ns==20&&f.last_result==-4);
    assert(a.calls==1&&a.attempts==2&&a.ns==100&&a.last_result==2);
    vk_present_reject_timing snap=vk_present_reject_take(&f);
    assert(snap.calls==2&&!f.calls&&!f.first&&!f.ns&&!f.last_result);
    assert(a.calls==1);
    assert(vk_present_reject_add(&f,700,200,200,1,1));
    assert(f.first==700&&f.calls==1&&!f.ns);
    puts("separate rejection timing, attempts, invalid input and drain PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(code)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            '-I', str(ROOT / 'nxnative/dm/android'), str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
