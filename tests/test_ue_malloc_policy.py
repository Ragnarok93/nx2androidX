"""Allocator span-alignment policy, compiled against the production header."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class UnrealMallocPolicy(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_span_alignment(self):
        source = r'''
#include <assert.h>
#include "ue_malloc_policy.h"
int main(void) {
    assert(ue_malloc_alignment(0, 0) == 16);
    assert(ue_malloc_alignment(65535, 4096) == 4096);
    assert(ue_malloc_alignment(65536, 4096) == 65536);
    assert(ue_malloc_alignment(131072, 131072) == 131072);
    assert(ue_malloc_alignment(65536, 98304) == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(source)
            exe = p.with_suffix('.exe')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'nxnative/dm/host'), str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
