"""A continuously eligible peer gets first refusal; abandoned requests expire."""
from pathlib import Path
import subprocess, tempfile, unittest

ROOT = Path(__file__).resolve().parents[1]

class RecoveryFairness(unittest.TestCase):
    def test_live_waiter_handoff_and_expiry(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_quality_recovery.h"
#define MS(x) (UINT64_C(1000000)*(x))
int main(void) {
    dm_quality_recovery p=DM_QUALITY_RECOVERY_INIT;
    assert(dm_quality_recovery_temporal_begin(&p,MS(1)));
    dm_quality_recovery_temporal_finish(&p,MS(2),4000);
    assert(!dm_quality_recovery_fg_begin(&p,MS(3900)));
    assert(!dm_quality_recovery_temporal_begin(&p,MS(4002)));
    assert(dm_quality_recovery_fg_begin(&p,MS(4100)));
    assert(!dm_quality_recovery_temporal_begin(&p,MS(4101)));
    dm_quality_recovery_hold(&p,MS(4102),12000);
    dm_quality_recovery_fg_busy(&p,0);
    assert(!dm_quality_recovery_temporal_begin(&p,MS(16000)));
    assert(!dm_quality_recovery_fg_begin(&p,MS(16102)));
    assert(dm_quality_recovery_temporal_begin(&p,MS(16103)));
    dm_quality_recovery_temporal_finish(&p,MS(16104),0);
    assert(dm_quality_recovery_fg_begin(&p,MS(16105)));
    dm_quality_recovery_fg_busy(&p,0);
    // A mode change or lost eligibility stops renewing the waiter. The
    // other owner must not remain blocked by its abandoned request.
    assert(dm_quality_recovery_temporal_begin(&p,MS(17000)));
    assert(!dm_quality_recovery_fg_begin(&p,MS(17001)));
    dm_quality_recovery_temporal_finish(&p,MS(17002),0);
    assert(!dm_quality_recovery_temporal_begin(&p,MS(17003)));
    assert(dm_quality_recovery_temporal_begin(&p,MS(18002)));
    dm_quality_recovery_temporal_finish(&p,MS(18003),0);
    // Safety holds are independent of handoff and cannot be shortened.
    dm_quality_recovery_hold(&p,MS(19000),12000);
    assert(!dm_quality_recovery_fg_begin(&p,MS(19001)));
    assert(!dm_quality_recovery_temporal_begin(&p,MS(20000)));
    assert(dm_quality_recovery_temporal_begin(&p,MS(31000)));
    dm_quality_recovery_temporal_finish(&p,MS(31001),0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'case.c'; src.write_text(code)
            exe = src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',
                            '-I',str(ROOT/'nxnative/dm/android'),str(src),'-o',str(exe)],check=True)
            result = subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
