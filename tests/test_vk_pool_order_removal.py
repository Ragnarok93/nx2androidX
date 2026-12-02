"""Compare sorted pool-index removal with the former stable linear compaction."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class PoolOrderRemoval(unittest.TestCase):
    def test_pre_swap_removal_matches_linear_reference(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        def extract(name):
            start=source.index(name)
            return source[start:source.index('\n}',start)+2]
        production=extract('static void pool_ord_insert(')+ '\n'
        # Also compile the old function when testing the baseline.
        if 'static int pool_ord_find(' in source:
            production+=extract('static int pool_ord_find(')+'\n'
        production+=extract('static void pool_ord_remove(')+'\n'
        fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAXPOOL 8192
#define die(...) abort()
static struct {uint64_t lo,serial;} g_pool[MAXPOOL];
static uint16_t g_pool_ord[MAXPOOL],ref[MAXPOOL];
static int g_npool;
'''
        cases=r'''
static uint32_t rng=8341;
static unsigned rnd(void){rng=rng*1664525u+1013904223u;return rng>>8;}
static void remove_at(int i){
    int n=g_npool,last=n-1,w=0;
    for(int r=0;r<n;r++){uint16_t v=g_pool_ord[r];if(v!=i)ref[w++]=v==last?(uint16_t)i:v;}
    pool_ord_remove(i);g_pool[i]=g_pool[--g_npool];
    assert(!memcmp(ref,g_pool_ord,g_npool*sizeof *ref));
}
int main(void){
    for(int t=0;t<30000;t++){
        if(!g_npool||(g_npool<MAXPOOL&&(t<4096||rnd()%2))){
            int k=g_npool++;g_pool[k].lo=(rnd()%1024)*4096ull;g_pool[k].serial=t;pool_ord_insert(k);
        }else remove_at(rnd()%g_npool);
        for(int j=1;j<g_npool;j++)assert(g_pool[g_pool_ord[j-1]].lo<=g_pool[g_pool_ord[j]].lo);
    }
    while(g_npool)remove_at(rnd()%g_npool);
    puts("30000 mutations and final drain match reference");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(fixture+production+cases)
            exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
        self.assertIn('pool_ord_remove(i); g_pool[i] = g_pool[--g_npool];',source)
