"""Verify the actual locked pool lookup's nested range selection."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def overlap_fixture(source):
    start=source.index('enum { POOL_SPAN_BLOCK =')
    end=source.index('static void pool_span_rebuild(',start)
    first=source[start:end]
    start=source.index('static inline int pool_overlap_next(')
    return first+source[start:source.index('\n}',start)+2]+r'''
static void rebuild_spans(void){for(int i=0;i<g_npool;i++)pool_span_append(i);}
'''


class PoolNestedLookup(unittest.TestCase):
    def test_smallest_containing_pool_and_chunk_boundary(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = source.index('static vkpool_t *pool_lookup_locked(')
        end = source.index('\n}', start) + 2
        self.assertIn('r = pool_lookup_locked(addr, len, &across);', source)
        self.assertIn('else if (g_pool[j].end - g_pool[j].base < end - base) p->has_inner = 1;', source)
        harness = r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
typedef struct {uint64_t lo,hi,base,end;int has_inner;} vkpool_t;
 #define MAXPOOL 8
static vkpool_t g_pool[MAXPOOL];static uint16_t g_pool_ord[MAXPOOL];static int g_npool;
static uint32_t g_pool_gen;
''' + overlap_fixture(source) + source[start:end] + r'''
int main(void){
    g_pool_gen++; g_npool=2; g_pool_ord[0]=0;g_pool_ord[1]=1;
    g_pool[0]=(vkpool_t){20,80,20,80,0}; // inner starts first
    g_pool[1]=(vkpool_t){40,180,40,180,1}; // larger overlapping candidate
    rebuild_spans();
    int across=0;
    assert(pool_lookup_locked(50,10,&across)==&g_pool[0]&&"larger pool won overlapping lookup");
    assert(pool_lookup_locked(100,10,&across)==&g_pool[1]);
    assert(pool_lookup_locked(70,20,&across)==&g_pool[1]);
    // Last-start candidate not containing the whole range; smallest valid enclosing wins.
    g_pool_gen++; g_npool=3;g_pool_ord[0]=0;g_pool_ord[1]=1;g_pool_ord[2]=2;
    g_pool[0]=(vkpool_t){0,200,0,200,1};
    g_pool[1]=(vkpool_t){20,100,20,100,1};
    g_pool[2]=(vkpool_t){40,60,40,60,0};
    rebuild_spans();
    assert(pool_lookup_locked(50,30,&across)==&g_pool[1]);
    assert(pool_lookup_locked(50,5,&across)==&g_pool[2]);
    assert(pool_lookup_locked(150,5,&across)==&g_pool[0]);
    g_pool_gen++; g_npool=1;g_pool[0]=(vkpool_t){0,64,0,128,0};across=0;
    rebuild_spans();
    assert(!pool_lookup_locked(60,8,&across)&&across);
    assert(pool_lookup_locked(64,0,&across)==&g_pool[0]);
    puts("nested lookup passed");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(harness)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_repeated_nested_lookup_avoids_full_table_scan_until_mutation(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = source.index('static vkpool_t *pool_lookup_locked(')
        body = source[start:source.index('\n}', start) + 2]
        self.assertIn('vkpool_t *p = &g_pool[i];', body)
        body = body.replace('vkpool_t *p = &g_pool[i];', 'visits++; vkpool_t *p = &g_pool[i];')
        harness = r'''
#include <stdint.h>
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
typedef struct {uint64_t lo,hi,base,end;int has_inner;} vkpool_t;
 #define MAXPOOL 4096
static vkpool_t g_pool[MAXPOOL];
static uint16_t g_pool_ord[MAXPOOL];
static int g_npool;
static uint32_t g_pool_gen;
static uint64_t visits;
''' + overlap_fixture(source) + body + r'''
int main(void) {
    g_pool_gen=1; g_npool=4096;
    for(int i=0;i<g_npool;i++) {
        uint64_t a=(uint64_t)(i+1)*65536;
        g_pool[i]=(vkpool_t){a,a+65536,a,a+65536,1};
        g_pool_ord[i]=i;
    }
    rebuild_spans();
    int across=0;
    uint64_t addr=g_pool[1].lo+16;
    assert(pool_lookup_locked(addr,32,&across)==&g_pool[1]);
    assert(visits==1); // cold nested lookup only examines the overlapping candidate
    visits=0;
    for(int i=0;i<100;i++) {
        across=0;
        assert(pool_lookup_locked(addr,32,&across)==&g_pool[1]&&!across);
    }
    printf("repeated lookup full-table visits: %llu\n",(unsigned long long)visits);
    fflush(stdout);
    assert(visits==0);
    // The exact range now belongs to a smaller logical pool.
    g_pool[0]=(vkpool_t){addr,addr+64,addr,addr+64,0};
    g_pool_ord[0]=1;g_pool_ord[1]=0;g_pool_gen++;rebuild_spans();
    assert(pool_lookup_locked(addr,32,&across)==&g_pool[0]);
    // Cache a cross-chunk miss and prove it cannot outlive a table change.
    g_npool=1;g_pool_ord[0]=0;g_pool[0]=(vkpool_t){0,64,0,128,0};g_pool_gen++;rebuild_spans();
    across=0;assert(!pool_lookup_locked(60,8,&across)&&across);
    visits=0;across=0;assert(!pool_lookup_locked(60,8,&across)&&across&&!visits);
    g_pool[0].hi=128;g_pool_gen++;rebuild_spans();
    across=0;assert(pool_lookup_locked(60,8,&across)==&g_pool[0]&&!across);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(harness)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_cpu_address_uses_snapshot_before_table_slot_moves(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = source.index('int mtl_addr(')
        body = source[start:source.index('\n}', start) + 2]
        harness = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stddef.h>
#include <pthread.h>
#include <stdint.h>

typedef struct { uint64_t lo; } vkpool_t;
static vkpool_t slot;
static pthread_rwlock_t g_pool_mu = PTHREAD_RWLOCK_INITIALIZER;
static vkpool_t *pool_lookup_locked(uint64_t addr, uint64_t len, int *across) {
    (void)across;
    assert(pthread_rwlock_trywrlock(&g_pool_mu) != 0);
    return addr == 112 && len == 1 ? &slot : NULL;
}
static int recycle_on_unlock(pthread_rwlock_t *lock) {
    int err = pthread_rwlock_unlock(lock);
    assert(!pthread_rwlock_wrlock(lock));
    slot.lo = 400;
    assert(!pthread_rwlock_unlock(lock));
    return err;
}
#define pthread_rwlock_unlock recycle_on_unlock
''' + body + r'''
int main(void) {
    void *address = NULL;
    uint64_t offset = 0;
    slot.lo = 100;
    assert(mtl_addr(112, 0, &address, &offset));
    assert((uintptr_t)address == 100 && offset == 12 && slot.lo == 400);
    assert(!mtl_addr(112, 2, NULL, NULL));
    assert(!mtl_addr(UINT64_MAX, 2, NULL, NULL));
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'case.c'
            path.write_text(harness)
            exe = path.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-pthread', str(path), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
