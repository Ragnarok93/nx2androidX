"""Differentially test the pool placement overlap scan and mutation bounds."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PoolOverlapBlocks(unittest.TestCase):
    def test_ordered_overlap_scan_after_append_and_swap_removal(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = source.find('enum { POOL_SPAN_BLOCK =')
        if start >= 0:
            production = source[start:source.index('// The index kept in order', start)]
            production = production.replace('if (g_pool[j].lo < hi', 'visits++; if (g_pool[j].lo < hi')
        else:
            # The previous placement scans visit every dense table entry.
            self.assertIn('g_pool[j].lo < p->hi && g_pool[j].hi > p->lo', source)
            production = r'''
static void pool_span_append(int k) {(void)k;}
static void pool_span_removed(int k) {(void)k;}
static int pool_overlap_next(int j,uint64_t lo,uint64_t hi) {
    for (;j<g_npool;j++) {visits++; if(g_pool[j].lo<hi&&g_pool[j].hi>lo)return j;}
    return g_npool;
}
'''
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MAXPOOL 8192
static struct {uint64_t lo,hi,base,end;} g_pool[MAXPOOL];
static int g_npool;
static uint64_t visits;
''' + production + r'''
static void add(uint64_t lo,uint64_t hi){int k=g_npool++;g_pool[k].lo=lo;g_pool[k].hi=hi;pool_span_append(k);}
static void remove_at(int k){g_pool[k]=g_pool[--g_npool];pool_span_removed(k);}
static void compare(uint64_t lo,uint64_t hi){
    int j=pool_overlap_next(0,lo,hi);
    for(int k=0;k<g_npool;k++)if(g_pool[k].lo<hi&&g_pool[k].hi>lo){assert(j==k);j=pool_overlap_next(j+1,lo,hi);}
    assert(j==g_npool);
}
static uint32_t rng=98421;
static unsigned rnd(void){rng=rng*1664525u+1013904223u;return rng>>8;}
int main(void){
    for(int k=0;k<4096;k++)add((uint64_t)k*65536,(uint64_t)k*65536+4096);
    visits=0;compare(2048ull*65536+4,2048ull*65536+8);
    printf("4096 pools, localized query, inspected entries=%llu\n",(unsigned long long)visits);fflush(stdout);
    assert(visits<=32);
    compare(4096,65536);compare(0,UINT64_MAX);compare(UINT64_MAX-2,UINT64_MAX);
    // Duplicate starts, partially overlapping ranges, and a broad parent in a block.
    add(65536,65540);add(65536,65540);add(0,UINT64_MAX);
    compare(65535,65537);compare(UINT64_MAX-1,UINT64_MAX);
    remove_at(0);compare(65535,65537);remove_at(g_npool-1);compare(65535,65537);
    for(int t=0;t<20000;t++){
        if(!g_npool||(g_npool<MAXPOOL&&rnd()%2)){
            uint64_t lo=(uint64_t)(rnd()%2048)*4096,hi=lo+1+(rnd()%65536);add(lo,hi);
        }else remove_at(rnd()%g_npool);
        uint64_t lo=(uint64_t)(rnd()%4096)*4096;compare(lo,lo+1+(rnd()%65536));
    }
    while(g_npool)remove_at(rnd()%g_npool);
    compare(0,UINT64_MAX);add(UINT64_MAX-8,UINT64_MAX);compare(UINT64_MAX-2,UINT64_MAX);
    puts("20000 mutations, exact dense order, boundaries and final refill PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(code)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
        self.assertIn('pool_ord_insert(g_npool++); pool_span_append(g_npool-1);', source)
        self.assertIn('g_pool[i] = g_pool[--g_npool]; pool_span_removed(i);', source)
        self.assertIn('pool_overlap_next(0, p->lo, p->hi)', source)
