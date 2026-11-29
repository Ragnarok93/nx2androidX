"""Cancel queued recovery without revoking live ownership or safety holds."""
from pathlib import Path
import os, subprocess, tempfile, unittest

ROOT = Path(__file__).resolve().parents[1]

class RecoveryCancellation(unittest.TestCase):
    def test_cancellation_preserves_active_ownership_and_hold(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_quality_recovery.h"
#ifdef OLD_CANCEL
static void dm_quality_recovery_cancel(dm_quality_recovery *p,unsigned owner) {
    (void)p; (void)owner;
}
#endif
#define MS(x) (UINT64_C(1000000)*(x))
int main(void) {
    dm_quality_recovery p=DM_QUALITY_RECOVERY_INIT;
    assert(dm_quality_recovery_temporal_begin(&p,MS(1)));
    assert(!dm_quality_recovery_fg_begin(&p,MS(2)));
    dm_quality_recovery_cancel(&p,DM_RECOVERY_FG);
    // Cancelling a pending FG request must leave the active temporal owner.
    assert(!dm_quality_recovery_fg_begin(&p,MS(3)));
    dm_quality_recovery_cancel(&p,DM_RECOVERY_FG);
    dm_quality_recovery_temporal_finish(&p,MS(4),0);
    assert(dm_quality_recovery_temporal_begin(&p,MS(5)));
    dm_quality_recovery_cancel(&p,DM_RECOVERY_TEMPORAL);
    assert(!dm_quality_recovery_fg_begin(&p,MS(6)));
    dm_quality_recovery_temporal_finish(&p,MS(7),4000);
    dm_quality_recovery_cancel(&p,DM_RECOVERY_FG);
    assert(!dm_quality_recovery_fg_begin(&p,MS(8)));
    dm_quality_recovery_cancel(&p,DM_RECOVERY_FG);
    assert(!dm_quality_recovery_temporal_begin(&p,MS(4006)));
    dm_quality_recovery_cancel(&p,DM_RECOVERY_TEMPORAL);
    assert(dm_quality_recovery_fg_begin(&p,MS(4007)));
    assert(!dm_quality_recovery_temporal_begin(&p,MS(4008)));
    dm_quality_recovery_cancel(&p,DM_RECOVERY_TEMPORAL);
    dm_quality_recovery_cancel(&p,DM_RECOVERY_FG);
    assert(!dm_quality_recovery_temporal_begin(&p,MS(4009)));
    dm_quality_recovery_cancel(&p,DM_RECOVERY_TEMPORAL);
    dm_quality_recovery_fg_busy(&p,0);
    assert(dm_quality_recovery_fg_begin(&p,MS(4010)));
    dm_quality_recovery_fg_busy(&p,0);
    // Cancelling one owner must not discard its peer's live request.
    dm_quality_recovery_hold(&p,MS(5000),100);
    assert(!dm_quality_recovery_temporal_begin(&p,MS(5001)));
    assert(!dm_quality_recovery_fg_begin(&p,MS(5002)));
    dm_quality_recovery_cancel(&p,DM_RECOVERY_FG);
    assert(!dm_quality_recovery_fg_begin(&p,MS(5100)));
    assert(dm_quality_recovery_temporal_begin(&p,MS(5101)));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c'; src.write_text(code); exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',
                *(['-DOLD_CANCEL'] if os.getenv('OLD_CANCEL') else []),
                '-I',str(ROOT/'nxnative/dm/android'),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
