"""Test production nested-pool restore spans with a deterministic mapping boundary."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PoolNestedRestore(unittest.TestCase):
    def test_live_children_and_parent_boundaries(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()

        def extract(signature):
            start = source.index(signature)
            return source[start:source.index('\n}', start) + 2]

        span_start = source.index('enum { POOL_SPAN_BLOCK =')
        span_end = source.index('static void pool_span_rebuild(', span_start)
        overlap = source[span_start:span_end] + extract('static inline int pool_overlap_next(') + r'''
static void rebuild_spans(void){for(int i=0;i<g_npool;i++)pool_span_append(i);}
'''
        finalize = extract('void mtl_pool_del(')
        self.assertIn('vkpool_t span = p;', finalize)
        self.assertIn('pool_restore_plan_locked(&span,&nested,&inlazy)', finalize)
        self.assertLess(finalize.index('pool_restore_pages(&span,nested)'), finalize.index('if (nested) pthread_mutex_unlock(&g_nest_mu)'))
        self.assertLess(finalize.index('pool_restore_pages(&span,nested)'), finalize.index('if (inlazy) pthread_mutex_unlock(&g_lazy_mu)'))
        harness = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <pthread.h>
#include <string.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
#include "gfx_vk_pool_restore.h"
/* All addresses in this nested ownership fixture are mapped. */
static int64_t dm_alias_unmapped(uint64_t addr,size_t n) {(void)addr;(void)n;return 0;}
typedef struct {uint64_t base,end,lo,hi,boff;int zero_copy,fd;uint64_t left;int lazy;} vkpool_t;
#define MAXPOOL 4096
static vkpool_t g_pool[MAXPOOL];static int g_npool;
static unsigned ownership_visits;
static pthread_rwlock_t g_pool_mu=PTHREAD_RWLOCK_INITIALIZER;
static uint8_t memory[256], backing[4][256];
static unsigned writes[256], owner[256];
static unsigned reads, anonymous;
static int pool_fd(const vkpool_t *p,int *own){*own=0;return p->zero_copy?p->fd:-1;}
static void record(void *at,size_t n,unsigned id){size_t off=(uint8_t*)at-memory;assert(off+n<=sizeof memory);for(size_t i=off;i<off+n;i++){writes[i]++;owner[i]=id;}}
static void copy_back(uint8_t *at,size_t n){anonymous++;record(at,n,0);}
static void *mock_mmap(void *at,size_t n,int prot,int flags,int fd,off_t off){(void)prot;(void)flags;assert(fd>0&&fd<4&&off>=0&&(uint64_t)off+n<=256);if(!at){reads++;return backing[fd]+off;}record(at,n,(unsigned)fd);return at;}
static int mock_munmap(void *at,size_t n){(void)at;(void)n;return 0;}
#define mmap mock_mmap
#define munmap mock_munmap
#define VKLOG(...) ((void)0)
''' + overlap + '\n'.join(extract(signature).replace(
            'static int pool_range_within(const vkpool_t *q, const vkpool_t *p) {',
            'static int pool_range_within(const vkpool_t *q, const vkpool_t *p) { ownership_visits++;') for signature in (
            'static int pool_range_within(', 'static int pool_within(',
            'static void pool_copy_back(', 'static int pool_restore_plan_locked(',
            'static void pool_restore_pages(')) + r'''
static vkpool_t pool(unsigned lo,unsigned hi,unsigned base,unsigned end,int fd){uint64_t m=(uintptr_t)memory;return (vkpool_t){m+base,m+end,m+lo,m+hi,0,fd>0,fd,0,0};}
static void reset(void){memset(writes,0,sizeof writes);memset(owner,0,sizeof owner);reads=anonymous=0;g_npool=0;}
int main(void){
    reset();vkpool_t p=pool(32,160,32,160,1);
    g_pool[g_npool++]=pool(64,96,64,96,2);
    pool_copy_back(&p);
    for(unsigned i=32;i<160;i++)assert(writes[i]==(i<64||i>=96)&&"live child pages remapped by outer removal");
    assert(anonymous==2 && !reads);
    reset();p=pool(32,128,32,128,1);
    g_pool[g_npool++]=pool(0,256,0,256,2);
    g_pool[g_npool++]=pool(80,224,80,224,3);
    pool_copy_back(&p);
    for(unsigned i=32;i<128;i++)assert(writes[i]==1&&owner[i]==(i<80?2u:3u)&&"more specific parent start crossed");
    assert(reads==2&&!anonymous);
    reset();p=pool(32,160,32,160,1);
    g_pool[g_npool++]=pool(0,256,0,256,2);
    g_pool[g_npool++]=pool(48,96,48,96,3);
    g_pool[g_npool++]=pool(80,112,80,112,1);
    pool_copy_back(&p);
    for(unsigned i=32;i<160;i++)assert(writes[i]==(i<48||i>=112));
    assert(reads==2&&!anonymous);
    reset();p=pool(32,128,32,128,1);
    g_pool[g_npool++]=pool(0,256,0,256,2);
    g_pool[g_npool++]=pool(80,224,80,224,0);
    pool_copy_back(&p);
    for(unsigned i=32;i<128;i++)assert(writes[i]==1&&owner[i]==(i<80?2u:0u));
    assert(reads==1&&anonymous==1);
    reset();p=pool(32,160,32,160,0);p.left=96;
    g_pool[g_npool++]=pool(64,96,64,96,2);
    g_pool[g_npool++]=pool(0,256,0,256,3);
    int nested=0,inlazy=0;
    vkpool_t span=p;
    rebuild_spans();
    if(pool_restore_plan_locked(&span,&nested,&inlazy))pool_restore_pages(&span,nested);
    for(unsigned i=32;i<160;i++)assert(writes[i]==(i<64||(i>=96&&i<128))&&"failed lazy restoration overwrote live child or untouched suffix");
    assert(nested&&!inlazy&&reads==2&&!anonymous);
    reset();p=pool(32,160,32,160,0);p.left=32;
    g_pool[g_npool++]=pool(0,256,0,256,0);g_pool[0].lazy=1;
    span=p;nested=inlazy=0;
    rebuild_spans();
    assert(pool_restore_plan_locked(&span,&nested,&inlazy)&&nested&&inlazy);
    pool_restore_pages(&span,nested);
    assert(anonymous==1 && writes[32] && !writes[64]);
    reset();p=pool(32,160,32,160,0);span=p;
    assert(!pool_restore_plan_locked(&span,&nested,&inlazy)&&!nested&&!inlazy);
    // A localized restore span must not inspect unrelated logical owners.
    g_npool=MAXPOOL;
    for(int i=0;i<g_npool;i++){
        uint64_t a=(uint64_t)(i+1)*65536;
        g_pool[i]=(vkpool_t){.base=a,.end=a+4096,.lo=a,.hi=a+4096,.zero_copy=1,.fd=1};
    }
    rebuild_spans();ownership_visits=0;
    span=(vkpool_t){.base=65528,.end=73728,.lo=65528,.hi=73728,.zero_copy=1};
    assert(pool_restore_plan_locked(&span,&nested,&inlazy)&&nested&&!inlazy&&ownership_visits==2);
    puts("nested restore boundaries passed");
}
'''
        with tempfile.TemporaryDirectory() as directory:
            case = Path(directory) / 'restore.c'
            case.write_text(harness)
            executable = case.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-pthread', '-I', str(ROOT / 'nxnative/dm/android'), str(case), '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)
