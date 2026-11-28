"""Recovery admission must respect live graph ownership beyond a timer."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
class QualityTransition(unittest.TestCase):
    def test_active_transition_outlives_lease(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_quality_recovery.h"
int main(void){
#ifndef BUSY_GATE
    fprintf(stderr,"no live graph transition veto\n");return 1;
#else
    dm_quality_recovery p={0};
    assert(dm_quality_recovery_claim(&p,100,12000));
    dm_quality_recovery_fg_busy(&p,1);
    assert(!dm_quality_recovery_claim(&p,20000000000ULL,4000));
    assert(!dm_quality_recovery_claim(&p,80000000000ULL,4000));
    dm_quality_recovery_fg_busy(&p,0);
    assert(dm_quality_recovery_claim(&p,80000000000ULL,4000));
    // A safety reduction can extend the lease without requesting admission.
    dm_quality_recovery_fg_busy(&p,1);
    dm_quality_recovery_hold(&p,81000000000ULL,12000);
    dm_quality_recovery_fg_busy(&p,0);
    assert(!dm_quality_recovery_claim(&p,92000000000ULL,4000));
    assert(dm_quality_recovery_claim(&p,93000000000ULL,4000));
    // Busy publication never changes the independent timed lease.
    dm_quality_recovery_fg_busy(&p,1);dm_quality_recovery_fg_busy(&p,0);
    assert(!dm_quality_recovery_claim(&p,95000000000ULL,4000));
    assert(dm_quality_recovery_claim(&p,97000000000ULL,4000));
#endif
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-o',str(exe)]
            if 'dm_quality_recovery_fg_busy(' in (android/'gfx_vk_quality_recovery.h').read_text():cmd.append('-DBUSY_GATE')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
