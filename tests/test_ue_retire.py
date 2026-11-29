"""Exercise the production ring's retention, global capacity and drain behavior."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class UnrealRetirePolicy(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_retire_budget_and_lifetime(self):
        source = r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "ue_retire.h"
static int frees;
static void dispose(void *p) { ++frees; free(p); }
int main(void) {
    ue_retire_ring a = {0}, b = {0}; _Atomic size_t held = 0;
    void *p = malloc(32); memset(p, 0xab, 32);
    assert(ue_retire_offer(&a, &held, 64, p, 32, dispose));
    assert(!frees && ((unsigned char *)p)[0] == 0xab && held == 32);
    assert(ue_retire_contains(&a, p));
    void *q = malloc(32); assert(ue_retire_offer(&b, &held, 64, q, 32, dispose));
    void *r = malloc(1); assert(!ue_retire_offer(&b, &held, 64, r, 1, dispose)); free(r);
    ue_retire_drain(&a, &held, dispose); assert(frees == 1 && held == 32);
    ue_retire_drain(&b, &held, dispose); assert(frees == 2 && held == 0);
    for (int i = 0; i < 17; ++i) assert(ue_retire_offer(&a, &held, 1024, malloc(8), 8, dispose));
    assert(frees == 3 && held == 128);
    ue_retire_drain(&a, &held, dispose); assert(frees == 19 && held == 0);
    ue_retire_drain(&a, &held, dispose); assert(frees == 19);
    p = malloc(1); assert(!ue_retire_offer(&a, &held, 1024, p, 32769, dispose)); free(p);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(source.lstrip())
            exe = p.with_suffix('.exe')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'nxnative/dm/host'), str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
