"""NVN pool range validation before mapping or touching storage."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PoolBounds(unittest.TestCase):
    def test_signed_offsets_and_unsigned_lengths(self):
        source = r'''#include <assert.h>
#include "nvn_pool_bounds.h"
int main(void) {
    assert(nvn_pool_range_fits(0,0x24000,0x24000));
    assert(nvn_pool_range_fits(0x20000,0x4000,0x24000));
    assert(nvn_pool_range_fits(0x24000,0,0x24000));
    assert(!nvn_pool_range_fits(0,0x40000,0x24000));
    assert(!nvn_pool_range_fits(-1,1,0x24000));
    assert(!nvn_pool_range_fits(0x24001,0,0x24000));
    assert(!nvn_pool_range_fits(0x1000,UINT64_MAX-0xfff,0x24000));
    assert(!nvn_pool_range_fits(INT64_MAX,UINT64_MAX,UINT64_MAX-1));
    assert(nvn_pool_range_fits(INT64_MAX,UINT64_MAX-(uint64_t)INT64_MAX,UINT64_MAX));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(source)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(ROOT/'nxnative/dm/gfx/nvn'),
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)

    def test_mapping_batch_preflight(self):
        src = (ROOT/'nxnative/dm/gfx/nvn/hle_nvn.c').read_text()
        start = src.index('static int vpool_preflight(')
        end = src.index('\n}', start) + 2
        fixture = r'''#include <assert.h>
#include "nvn_pool_bounds.h"
typedef struct { void *mem; uint64_t size; } pool_t;
typedef struct { const pool_t *phys; int64_t poff,voff; uint64_t size; } map_req;
'''
        cases = r'''
int main(void) {
    char backing;
    pool_t virt={0,0x40000},phys={&backing,0x24000};
    map_req r[2]={{&phys,0,0,0x20000},{&phys,0x20000,0x20000,0x4000}};
    assert(vpool_preflight(&virt,2,r));
    r[1].size=0x5000; assert(!vpool_preflight(&virt,2,r));
    r[1].size=UINT64_MAX-0x1ffff; assert(!vpool_preflight(&virt,2,r));
    r[1].size=0x4000; r[1].poff=-1; assert(!vpool_preflight(&virt,2,r));
    r[1].phys=0; assert(vpool_preflight(&virt,2,r));
    r[1].voff=0x40000; assert(!vpool_preflight(&virt,2,r));
    assert(!vpool_preflight(&virt,-1,r));
    assert(!vpool_preflight(&virt,1,0));
    assert(vpool_preflight(&virt,0,0));
    phys.mem=0; assert(!vpool_preflight(&virt,1,r));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(fixture + src[start:end] + cases)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(ROOT/'nxnative/dm/gfx/nvn'),
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
