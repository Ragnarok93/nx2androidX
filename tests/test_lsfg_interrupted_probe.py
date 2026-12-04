"""An interrupted adaptive LSFG probe must not publish an unverified limit."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
LSFG = ROOT / 'nxnative/dm/android/lsfg'


class InterruptedProbe(unittest.TestCase):
    def test_stall_and_clock_discontinuity_restore_accepted_generation_limit(self):
        source = r'''
#include <assert.h>
#include "lsfg.h"
int main(void) {
    lsfg_pacer p = {.last_frame=9.0,.probe_until=10,.limit=2,
        .probe_previous_limit=1,.output_credit=.5f,.smoothed_interval=.016f,
        .mode_target=120,.probe_failures=2};
    lsfg_plan r=lsfg_pacer_plan(&p,3,2,120,9.5);
    assert(!r.generations && !r.warm);
    assert(p.limit==1 && !p.probe_until && p.next_probe>=9.75);
    assert(p.stable_until==10.5 && !p.output_credit && !p.smoothed_interval);
    assert(p.probe_failures==2);
    p.last_frame=10; p.limit=3; p.probe_until=11; p.probe_previous_limit=2; p.next_probe=15;
    r=lsfg_pacer_plan(&p,3,2,120,9.9);
    assert(!r.generations && p.limit==2 && !p.probe_until && p.next_probe==15);
    p.last_frame=11; p.limit=3;
    r=lsfg_pacer_plan(&p,3,4,0,11.5);
    assert(!r.generations && p.limit==3); // no pending probe: fixed policy unaffected
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path=pathlib.Path(tmp)/'case.c'
            exe=path.with_suffix('')
            path.write_text(source)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(LSFG),str(path),str(LSFG/'lsfg_pacer.c'),
                            '-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
