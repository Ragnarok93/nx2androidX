"""Exercise production eager placement exclusions and rollback."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PoolEagerNested(unittest.TestCase):
    def test_preserve_live_children_on_eager_placement_and_failure(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()

        def extract(signature):
            start = source.index(signature)
            return source[start:source.index('\n}', start) + 2]

        span_start = source.index('enum { POOL_SPAN_BLOCK =')
        span_end = source.index('static void pool_span_rebuild(', span_start)
        overlap = source[span_start:span_end] + extract('static inline int pool_overlap_next(') + r'''
static void rebuild_spans(void){for(int i=0;i<g_npool;i++)pool_span_append(i);}
'''
        # The single-line comparator and struct definitions have no multiline ending.
        comparator = next(line for line in source.splitlines()
                          if line.startswith('static int pair_cmp('))
        add = extract('static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy) {')
        self.assertIn('pool_collect_inner_locked(p,&inr,&inn)', add)
        self.assertIn('collect_rc ? -7 : pool_zero_copy(p, (uint8_t *)mem, size, 0, &in)', add)
        harness = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
static uint8_t memory[128], backing[128];
static unsigned placed[128], restored[128], fixed_calls, fail_at, ro_rollbacks;
static void copy_back(uint8_t *mem,uint64_t n){size_t at=mem-memory;assert(at+n<=128);for(size_t i=at;i<at+n;i++)restored[i]++;}
static void *mock_mmap(void *at,size_t n,int prot,int flags,int fd,off_t off){(void)flags;(void)fd;assert(prot==(PROT_READ|PROT_WRITE));if(!at){assert(off>=0&&(uint64_t)off+n<=128);return backing+off;}if(++fixed_calls==fail_at)return MAP_FAILED;size_t pos=(uint8_t*)at-memory;assert(pos+n<=128);for(size_t i=pos;i<pos+n;i++)placed[i]++;return at;}
static int mock_munmap(void *at,size_t n){(void)at;(void)n;return 0;}
#define mmap mock_mmap
#define munmap mock_munmap
static int nvn_dirty_swap(void *at,size_t n,int (*fill)(void*,size_t,size_t,void*),void *ctx,size_t *done){(void)at;(void)n;(void)fill;(void)ctx;(void)done;assert(0);return -1;}
typedef struct {uint64_t base,end,lo,hi;int zero_copy;} vkpool_t;
#define MAXPOOL 4096
static vkpool_t g_pool[MAXPOOL];static int g_npool;
static unsigned ownership_visits;
typedef struct { const uint64_t *r; int n; } zcin_t;
typedef struct { int fd; uint64_t off; uint8_t *map; int prot; const zcin_t *in; } zcfill_t;
static int zc_anon_fill(void *at,size_t n,size_t off,void *ctx){(void)at;(void)n;(void)off;(void)ctx;ro_rollbacks++;return 0;}
''' + overlap + comparator + '\n' + '\n'.join(extract(signature).replace(
            'static int pool_range_within(const vkpool_t *q, const vkpool_t *p) {',
            'static int pool_range_within(const vkpool_t *q, const vkpool_t *p) { ownership_visits++;') for signature in (
            'static void zc_next_in(', 'static void zc_restore_writable(',
            'static int zc_fill(', 'static uint64_t zc_unplace(',
            'static int pool_range_within(', 'static int pool_within(',
            'static int pool_collect_inner_locked(', 'static int pool_merge_inner_ranges(')) + r'''
static void reset(void){memset(placed,0,sizeof placed);memset(restored,0,sizeof restored);fixed_calls=fail_at=ro_rollbacks=0;}
int main(void){
    uint64_t m=(uintptr_t)memory, bounds[]={m+32,m+64};zcin_t in={bounds,1};
    reset(); assert(!zc_unplace(memory,128,0,&in));
    for(unsigned i=0;i<128;i++)assert(restored[i]==(i<32||i>=64)&&"eager rollback overwrote live child");
    reset(); zcfill_t f={1,0,NULL,PROT_READ|PROT_WRITE,&in};fail_at=2;
    assert(zc_fill(memory,128,0,&f)==-6);
    for(unsigned i=0;i<128;i++)assert(restored[i]==(i<32)&&"failed fixed placement must restore only changed writable pages");
    assert(!ro_rollbacks);
    reset();assert(!zc_fill(memory,128,0,&f));
    for(unsigned i=0;i<128;i++)assert(placed[i]==(i<32||i>=64));
    vkpool_t p={m,m+128,m,m+128,0};
    g_pool[0]=(vkpool_t){m+48,m+80,m+48,m+80,1};
    g_pool[1]=(vkpool_t){m+32,m+56,m+32,m+56,1};
    g_pool[2]=(vkpool_t){m+90,m+100,m+90,m+100,1};
    g_pool[3]=(vkpool_t){m+1,m+20,m+1,m+20,0};g_npool=4;
    uint64_t *r=NULL;int n=0;
    rebuild_spans();
    assert(!pool_collect_inner_locked(&p,&r,&n));n=pool_merge_inner_ranges(r,n);
    assert(n==2&&r[0]==m+32&&r[1]==m+80&&r[2]==m+90&&r[3]==m+100);free(r);
    // A localized child range in a large table must not test unrelated ownership.
    g_npool=MAXPOOL;
    for(int i=0;i<g_npool;i++){
        uint64_t a=(uint64_t)(i+1)*65536;
        g_pool[i]=(vkpool_t){a,a+4096,a,a+4096,1};
    }
    rebuild_spans();ownership_visits=0;
    p=(vkpool_t){65528,73728,65528,73728,0};r=NULL;n=0;
    assert(!pool_collect_inner_locked(&p,&r,&n)&&n==1);
    assert(r[0]==65536&&r[1]==69632&&ownership_visits==1);free(r);
    puts("eager nested placement and rollback passed");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(harness)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
