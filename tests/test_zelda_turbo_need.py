"""Exercise demand-based KGSL turbo policy with deterministic source-frame observations."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class ZeldaTurboNeed(unittest.TestCase):
    def test_demand_hold_and_backoff(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_turbo_need.h"
#define S 1000000000ll
int main(void) {
    dm_turbo_need_state s = {0};
    assert(!dm_turbo_need_step(&s, 0, S, 0, 0, 5000000));
    assert(!dm_turbo_need_step(&s, 0, S, 3, 0, 5000000));
    assert(dm_turbo_need_step(&s, 0, S, 0, 1, 21000000));
    assert(dm_turbo_need_step(&s, 1, 10*S, 0, 0, 5000000));
    assert(dm_turbo_need_step(&s, 1, 11*S, 0, 1, 5000000));
    assert(dm_turbo_need_step(&s, 1, 11*S, 1, 0, 5000000));
    assert(dm_turbo_need_step(&s, 1, 11*S, 0, 0, 0));
    assert(dm_turbo_need_step(&s, 1, 11*S, 0, 0, 11700000));
    assert(!dm_turbo_need_step(&s, 1, 11*S, 0, 0, 11699999));
    assert(dm_turbo_need_step(&s, 0, 12*S, 4, 0, 13000000));
    assert(s.hold == 20*S && s.limit == 9360000);
    assert(dm_turbo_need_step(&s, 1, 32*S, 0, 0, 9500000));
    assert(!dm_turbo_need_step(&s, 1, 32*S, 0, 0, 9000000));
    for (int i=0; i<12; ++i) {
        int64_t now = s.off_at + S;
        assert(dm_turbo_need_step(&s, 0, now, 4, 0, 10000000));
        assert(!dm_turbo_need_step(&s, 1, now+s.hold, 0, 0, 5000000));
    }
    assert(s.hold == 300*S && s.limit == 6000000);
    assert(!dm_turbo_need_step(&s, 0, s.off_at + 31*S, -1, 0, 5000000));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / 'test.c'
            exe = Path(tmp) / 'test'
            c.write_text(code, encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'nxnative/dm/android'), str(c),
                            '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
