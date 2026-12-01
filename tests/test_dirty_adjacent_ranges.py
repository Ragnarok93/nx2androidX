"""Cross-pool dirty tracking: preserve the fast path and reject real gaps."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AdjacentDirtyRanges(unittest.TestCase):
    def test_protect_and_check_all_adjacent_pools(self):
        src = (ROOT/'nxnative/dm/gfx/nvn/nvn_dirty.c').read_text()
        a = src.index('static range_t *find_span(')
        b = src.index('\n}', a)+2
        if 'static range_t *find_prefix_locked(' in src:
            b = src.index('\n}',src.index('static range_t *find_prefix_locked(',b))+2
        c = src.index('int nvn_dirty_tracked(')
        d = src.index('\n}', src.index('int nvn_dirty_since_span(',c))+2
        fixture = r'''#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
#include <sys/mman.h>
#define PG_NONE 0
#define PG_PROT 1
#define PG_BUSY 2
typedef struct {uintptr_t base,end;_Atomic uint8_t state[4];_Atomic uint32_t span[4],nmp;_Atomic uint64_t gen[4],last;_Atomic int live;} range_t;
static range_t ranges[3];
static _Atomic int g_nr=3;
static _Atomic uint64_t g_now=10;
static unsigned g_shift=12;
static pthread_mutex_t g_slot_mu=PTHREAD_MUTEX_INITIALIZER;
static range_t *rg(int i){return &ranges[i];}
static int live_at(int i){return atomic_load(&ranges[i].live);}
static int mp(uintptr_t a,size_t len,int prot){(void)a;(void)len;(void)prot;return 0;}
static void init(int i,uintptr_t b,uintptr_t e){ranges[i].base=b;ranges[i].end=e;ranges[i].live=1;}
'''
        cases = r'''
int main(void){
    init(0,0x1000,0x3000);init(1,0x3000,0x5000);init(2,0x6000,0x7000);
    assert(nvn_dirty_tracked((void*)0x1000,0x4000));
    assert(!nvn_dirty_tracked((void*)0x1000,0x6000));
    assert(!nvn_dirty_tracked((void*)(UINTPTR_MAX-1),4));
    nvn_dirty_protect((void*)0x1000,0x6000);
    assert(ranges[0].state[0]==PG_PROT && ranges[0].state[1]==PG_PROT);
    assert(ranges[1].state[0]==PG_PROT && ranges[1].state[1]==PG_PROT);
    assert(ranges[2].state[0]==PG_PROT);
    assert(!nvn_dirty_since_span(NULL,(void*)0x1000,0x4000,10));
    assert(nvn_dirty_since_span(NULL,(void*)0x1000,0x6000,10));
    ranges[1].gen[1]=11;ranges[1].last=11;
    assert(nvn_dirty_since_span(NULL,(void*)0x1000,0x4000,10));
    assert(!nvn_dirty_since_span(NULL,(void*)0x1000,0x4000,11));
    ranges[0].gen[0]=12;ranges[0].last=12;
    assert(nvn_dirty_since_span(NULL,(void*)0x1000,0x4000,11));
    assert(nvn_dirty_since_span(NULL,(void*)(UINTPTR_MAX-1),4,99));
    ranges[1].live=0;
    assert(!nvn_dirty_tracked((void*)0x1000,0x4000));
    assert(nvn_dirty_since_span(NULL,(void*)0x1000,0x4000,99));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[a:b]+'\n'+src[c:d]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-variable','-pthread','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
