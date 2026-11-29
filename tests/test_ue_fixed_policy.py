"""Host fixed-rate policy: complete metadata, active flag and finite positive rates."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class FixedPolicy(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_fixed_rate_contract(self):
        source = r'''
#include <assert.h>
#include <math.h>
#include "ue_fixed_policy.h"
int main(void) {
    const uint64_t flag = (0x9c4u << 8) | 0x40;
    assert(ue_fixed_metadata_valid(0xa5d8, 0x9c8, flag, 0xa000, 0xc000));
    assert(!ue_fixed_metadata_valid(0xbffc, 0x9c8, flag, 0xa000, 0xc000));
    assert(!ue_fixed_metadata_valid(0xa5d8, 0x9c8, flag | 1, 0xa000, 0xc000));
    assert(!ue_fixed_metadata_valid(0xa5d8, 0x9c4, flag, 0xa000, 0xc000));
    assert(!ue_fixed_metadata_valid(0xa5d8, 0x9c8, flag, 0xa000, 0xa5dc));
    assert(ue_fixed_should_write(0x40, 0x40, 30, 60));
    assert(ue_fixed_should_write(0x40, 0x40, 60, 40));
    assert(!ue_fixed_should_write(0x00, 0x40, 30, 60));
    assert(!ue_fixed_should_write(0x40, 0x40, 30, -1));
    assert(!ue_fixed_should_write(0x40, 0x40, 30, 0));
    assert(!ue_fixed_should_write(0x40, 0x40, 60, 60));
    assert(!ue_fixed_should_write(0x40, 0x40, NAN, 60));
    assert(!ue_fixed_should_write(0x40, 0x40, INFINITY, 60));
    assert(!ue_fixed_should_write(0x40, 0x40, 0, 60));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(source)
            exe = p.with_suffix('.exe')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'nxnative/dm/host'), str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
