"""Fixed LSFG recovery uses three valid intervals, not adaptive evaluation time."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
LSFG = ROOT / 'nxnative/dm/android/lsfg'

class FixedRewarm(unittest.TestCase):
    def test_hitch_recovery_and_burst_rejection(self):
        code = r'''
#include "lsfg.h"
#include <assert.h>
int main(void) {
    lsfg_pacer p={.fixed_base=30};
    double t=10.;
    assert(!lsfg_pacer_plan(&p,3,2,0,t).warm);
    for (unsigned i=0;i<12;i++) {
        t+=1./30.;
        assert(lsfg_pacer_plan(&p,3,2,0,t).generations==1);
    }
    t+=.15;
    assert(!lsfg_pacer_plan(&p,3,2,0,t).warm);
    for (unsigned i=0;i<2;i++) {
        t+=1./30.;
        lsfg_plan plan=lsfg_pacer_plan(&p,3,2,0,t);
        assert(plan.warm && !plan.generations);
    }
    t+=1./30.;
    assert(lsfg_pacer_plan(&p,3,2,0,t).generations==1);
    // A second hitch restarts recovery; a burst may not qualify.
    t+=.15;
    assert(!lsfg_pacer_plan(&p,3,2,0,t).warm);
    t+=1./30.;
    assert(!lsfg_pacer_plan(&p,3,2,0,t).generations);
    t+=.001;
    assert(!lsfg_pacer_plan(&p,3,2,0,t).warm);
    for (unsigned i=0;i<2;i++) {
        t+=1./30.;
        lsfg_plan plan=lsfg_pacer_plan(&p,3,2,0,t);
        assert(plan.warm && !plan.generations);
    }
    t+=1./30.;
    assert(lsfg_pacer_plan(&p,3,2,0,t).generations==1);
    // A skipped 30 Hz tick was previously interpolated up to 100 ms.
    t+=.067;
    assert(!lsfg_pacer_plan(&p,3,2,0,t).warm);
    for (unsigned i=1;i<=3;i++) {
        t+=1./30.;
        lsfg_plan step=lsfg_pacer_plan(&p,3,2,0,t);
        assert(step.warm && step.generations==(i==3));
    }
    // Sustained slower sources can stabilize without changing x2.
    for(unsigned i=0;i<30;i++) {
        t+=.067;
        lsfg_plan step=lsfg_pacer_plan(&p,3,2,0,t);
        if(i>=6) assert(step.warm && step.generations==1);
    }
    // Adaptive target keeps the existing one-second stabilization contract.
    p=(lsfg_pacer){.last_frame=20.,.probe_until=20.5,.limit=2,
        .probe_previous_limit=1,.output_credit=.5f,.smoothed_interval=.016f,.mode_target=120};
    lsfg_plan plan=lsfg_pacer_plan(&p,3,2,120,20.2);
    assert(!plan.warm && !plan.generations && p.stable_until==21.2 && p.limit==1);
    assert(!lsfg_pacer_plan(&p,3,2,120,20.24).warm);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c'; p.write_text(code); exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(LSFG),str(p),str(LSFG/'lsfg_pacer.c'),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
