"""Sizing policy for Unreal's virtual region; no device or game files."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class RegionPolicy(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_oversized_virtual_requests(self):
        source = r'''
#include <assert.h>
#include "ue_region_policy.h"
int main(void) {
    const uint64_t M = 1ull << 20, G = 1024 * M;
    assert(ue_region_cap(62*G, 16*G, 3200*M, 0, 0) == 1920*M);
    assert(ue_region_cap(62*G, 16*G, 3200*M, 1100*M, 0) == 896*M);
    assert(ue_region_cap(62*G, 16*G, 3200*M, 0, 1100*M) == 896*M);
    assert(ue_region_cap(62*G, 16*G+512*M, 3200*M, 0, 0) == 1408*M);
    assert(ue_region_cap(2*G, 16*G, 3200*M, 0, 0) == 2*G);
    assert(ue_region_cap(62*G, 16*G, 1024*M, 0, 0) == 62*G);
    assert(ue_region_cap(62*G, 16*G, 3200*M, 4*G, 0) == 62*G);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(source)
            exe = p.with_suffix('.exe')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'nxnative/dm/host'), str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
