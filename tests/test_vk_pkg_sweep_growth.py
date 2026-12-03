"""The protection sweep must not publish capacity for a failed LRU allocation."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
TEX=ROOT/'nxnative/dm/android/gfx_vk_tex.c'

class PackageSweepGrowth(unittest.TestCase):
    def test_actual_growth_with_allocation_failure(self):
        s=TEX.read_text()
        start=s.index('typedef struct { uint64_t used; vkimg_t *im; } pkg_age;')
        end=s.index('static int pkg_age_cmp',start)
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <assert.h>
typedef struct {int dummy;} vkimg_t;
static int fail;
static void *test_realloc(void *p,size_t n) {return fail?NULL:realloc(p,n);}
#define realloc test_realloc
'''+s[start:end]+r'''
int main(void) {
    pkg_age *v=NULL;size_t n=0,cap=0;
    vkimg_t image={0};
    fail=1;
    assert(!pkg_age_push(&v,&n,&cap,(pkg_age){1,&image})&&!v&&!n&&!cap);
    fail=0;
    for(size_t i=0;i<4096;i++)assert(pkg_age_push(&v,&n,&cap,(pkg_age){i,&image}));
    pkg_age *old=v;fail=1;
    assert(!pkg_age_push(&v,&n,&cap,(pkg_age){9999,&image}));
    assert(v==old&&n==4096&&cap==4096&&v[4095].used==4095);
    assert(!pkg_age_push(&v,&n,&cap,(pkg_age){9999,&image}));
    fail=0;assert(pkg_age_push(&v,&n,&cap,(pkg_age){9999,&image}));
    assert(n==4097&&cap==8192&&v[4096].used==9999);
    free(v);return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_idle_release_and_pressure_only_collection(self):
        s=TEX.read_text().split('void vk_tex_sweep(void) {',1)[1].split('void vk_tex_drop_pool(',1)[0]
        self.assertLess(s.index('nvn_dirty_release(im->pkg_mem'),s.index('int runs = nvn_dirty_runs();'))
        self.assertLess(s.index('if (runs > PKG_RUNS) for'),s.index('pkg_age_push(&v'))
        self.assertIn('collect_failed=1;break;',s)
        self.assertIn('m<2&&!collect_failed',s)
