"""Failed temporal preparation must not delay LSFG recovery."""
from pathlib import Path
import os, subprocess, tempfile, unittest
ROOT = Path(__file__).resolve().parents[1]

class TemporalRecovery(unittest.TestCase):
    def test_cancel_commit_and_independent_hold(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_quality_recovery.h"
int main(void) {
    dm_quality_recovery p=DM_QUALITY_RECOVERY_INIT;
    assert(dm_quality_recovery_temporal_begin(&p,100));
    assert(!dm_quality_recovery_fg_begin(&p,101));
    assert(!dm_quality_recovery_claim(&p,101,1));
    assert(!dm_quality_recovery_temporal_begin(&p,101));
    dm_quality_recovery_temporal_finish(&p,102,0);
    assert(dm_quality_recovery_fg_begin(&p,103));
    assert(!dm_quality_recovery_temporal_begin(&p,104));
    dm_quality_recovery_fg_busy(&p,0);
    assert(dm_quality_recovery_temporal_begin(&p,105));
    dm_quality_recovery_temporal_finish(&p,200,4000);
    assert(!dm_quality_recovery_fg_begin(&p,4000000199ULL));
    assert(dm_quality_recovery_fg_begin(&p,4000000200ULL));
    dm_quality_recovery_fg_busy(&p,0);
    assert(dm_quality_recovery_temporal_begin(&p,4000000201ULL));
    dm_quality_recovery_hold(&p,4000000202ULL,12000);
    dm_quality_recovery_temporal_finish(&p,4000000203ULL,0);
    assert(!dm_quality_recovery_fg_begin(&p,16000000201ULL));
    assert(dm_quality_recovery_fg_begin(&p,16000000202ULL));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'; p.write_text(code); exe = p.with_suffix('')
            subprocess.run([os.environ.get('CC','cc'), '-std=c11','-Wall','-Wextra','-Werror','-pthread',
                '-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            result = subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
