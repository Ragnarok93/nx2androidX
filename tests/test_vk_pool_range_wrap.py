"""Reject wrapping GPU address ranges before any lookup or cached hit."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PoolRangeWrap(unittest.TestCase):
    def test_cold_and_cached_lookups_reject_wrap(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = src.index('static vkpool_t *pool_find(uint64_t addr, uint64_t len) {')
        end = src.index('\n}', start)+2
        fixture = r'''#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <stddef.h>
#define LOG(...) ((void)0)
typedef struct {uint64_t lo,hi,serial,lazy_at;int has_inner,lazy,used;} vkpool_t;
static vkpool_t pool={.lo=0x1000,.hi=0x25000,.serial=1};
static uint32_t g_pool_gen=1;static int g_pool_slots=1,g_pool_mu;
static uint64_t g_used_bytes;static unsigned lookups;
static void pthread_rwlock_rdlock(int *p){(void)p;}
static void pthread_rwlock_unlock(int *p){(void)p;}
static vkpool_t *pool_lookup_locked(uint64_t addr,uint64_t len,int *across){
    (void)across;lookups++;
    return addr>=pool.lo && addr+len<=pool.hi ? &pool : NULL;
}
static uint64_t pool_ns(void){return 0;}
static int pool_back(vkpool_t *p,uint64_t s){(void)p;(void)s;return -1;}
'''
        cases = r'''
int main(void){
    assert(!pool_find(0x1000,UINT64_MAX));assert(lookups==0);
    assert(pool_find(0x1000,0x24000)==&pool);assert(lookups==1);
    assert(!pool_find(0x1000,UINT64_MAX));assert(lookups==1);
    assert(!pool_find(UINT64_MAX,2));assert(lookups==1);
    assert(!pool_find(0x1000,0x40000));assert(lookups==2);
    assert(pool_find(0x1000,1)==&pool);assert(lookups==2);
    g_pool_slots=0;
    assert(!pool_find(0x1000,UINT64_MAX));assert(lookups==2);
    assert(pool_find(0x1000,1)==&pool);assert(lookups==2);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
