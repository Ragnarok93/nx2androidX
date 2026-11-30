import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative/dm/android"


class PresentCpuTimingTests(unittest.TestCase):
    def test_stage_accounting(self):
        source = r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_present_cpu_timing.h"
int main(void){
    vk_present_cpu_timing s={0};
    uint64_t a[9]={100,101,103,106,110,115,121,128,136};
    assert(vk_present_cpu_timing_add(&s,600,a,1));
    uint64_t b[9]={200,210,220,230,240,250,260,270,280};
    assert(vk_present_cpu_timing_add(&s,600,b,0));
    for(unsigned i=0;i<8;i++){assert(s.ns[i]==i+1+10);assert(s.max_ns[i]==10);}
    assert(s.first==600&&s.last==600&&s.calls==2&&s.accepted==1);
    a[2]=99;assert(!vk_present_cpu_timing_add(&s,601,a,1));
    assert(!vk_present_cpu_timing_add(&s,599,b,1));
    assert(!vk_present_cpu_timing_add(&s,0,b,1));
    assert(s.calls==2&&s.last==600);
    assert(vk_present_cpu_timing_add(&s,601,b,1));
    vk_present_cpu_timing snap=vk_present_cpu_timing_take(&s);
    assert(snap.calls==3&&snap.accepted==2&&snap.last==601&&!s.calls&&!s.first&&!s.ns[0]);
    puts("present stage accounting PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "test.c"
            exe = pathlib.Path(tmp) / "test"
            src.write_text(source)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ANDROID), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
