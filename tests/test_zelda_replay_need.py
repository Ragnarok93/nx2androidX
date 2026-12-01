"""Verify the replay affinity policy without Android CPU-frequency access."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class ZeldaReplayNeed(unittest.TestCase):
    def test_demand_dwell_and_failed_transition(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_replay_need.h"
#define S 1000000000ll
int main(void) {
    dm_replay_need_state s = {0};
    assert(dm_replay_need_step(&s, S, 0) == 0);
    assert(dm_replay_need_step(&s, S, 9000000) == 0);
    assert(dm_replay_need_step(&s, S, 9000001) == 1);
    assert(!s.pinned); /* failure must not commit a transition */
    assert(dm_replay_need_step(&s, 2*S, 10000000) == 1);
    dm_replay_need_commit(&s, 1);
    assert(s.pinned);
    for (int i=3; i<22; ++i)
        assert(dm_replay_need_step(&s, i*S, 5000000) == 0);
    assert(dm_replay_need_step(&s, 22*S, 7000000) == 0);
    for (int i=23; i<43; ++i)
        assert(dm_replay_need_step(&s, i*S, 5000000) == 0);
    assert(dm_replay_need_step(&s, 43*S, 5000000) == -1);
    assert(s.pinned); /* restore failed; retain ownership and retry */
    assert(dm_replay_need_step(&s, 44*S, 5000000) == -1);
    dm_replay_need_commit(&s, -1);
    assert(!s.pinned);
    assert(dm_replay_need_step(&s, 45*S, 10000000) == 1);
    dm_replay_need_commit(&s, 1);
    assert(dm_replay_need_step(&s, 46*S, 5000000) == 0);
    assert(dm_replay_need_step(&s, 90*S, 5000000) == 0); /* pause */
    assert(dm_replay_need_step(&s, 91*S, 0) == 0);
    assert(dm_replay_need_step(&s, 92*S, 5000000) == 0);
    assert(dm_replay_need_step(&s, 93*S, 6000000) == 0);
    assert(!s.low_since);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(code, encoding='utf-8')
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(ROOT / 'nxnative/dm/android'),
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
