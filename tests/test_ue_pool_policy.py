"""Texture pool opt-in policy: no mobile default and no reduction."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class UnrealPoolPolicy(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_explicit_floor_only(self):
        source = r'''
#include <assert.h>
#include "ue_pool_policy.h"
int main(void) {
    assert(ue_pool_target(0) == 0);
    assert(ue_pool_target("0") == 0);
    assert(ue_pool_target("512") == 512);
    assert(ue_pool_target("1024") == 1024);
    assert(ue_pool_target("1025") == -1);
    assert(ue_pool_target("999999999999999999") == -1);
    assert(ue_pool_target("-1") == -1);
    assert(ue_pool_target("512x") == -1);
    assert(ue_pool_target("") == -1);
    assert(ue_pool_raise(200, 512));
    assert(!ue_pool_raise(512, 512));
    assert(!ue_pool_raise(1000, 512));
    assert(!ue_pool_raise(-1, 512));
    assert(!ue_pool_raise(0, 512));
    assert(!ue_pool_raise(200, 0));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(source)
            exe = p.with_suffix('.exe')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'nxnative/dm/host'), str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
