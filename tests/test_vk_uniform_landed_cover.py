"""Verify landed uniform overlay copy elision against ordered byte replay."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class UniformLandedCover(unittest.TestCase):
    def test_latest_pending_cover_and_ordered_fallback(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = source.index('static void ubd_read_pending(')
        production = source[start:source.index('// The last intersecting pending update', start)]
        code = r'''
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#define VKLOG(...) do { (void)cov; } while(0)
static uint64_t done, g_ubd_racy;
static unsigned snapshots;
static int g_ninfl, g_nubd;
static struct {uint64_t lo,hi,fence;const uint8_t *data;} g_infl[16];
static struct {uint64_t lo,hi;const uint8_t *p;} g_ubd[8];
static uint8_t guest[65536], data[16][65536], actual[65536], expect[65536];
static size_t copied;
static uint64_t guest_memory_done(void){snapshots++;return done;}
static int vk_gpu_pending(uint64_t a,uint64_t n){(void)a;(void)n;return 0;}
static void *copy_hook(void *d,const void *s,size_t n){copied+=n;return memcpy(d,s,n);}
#define memcpy copy_hook
''' + production + r'''
#undef memcpy
static void compare(unsigned pos,unsigned n){
    uint64_t a=(uintptr_t)guest+pos;
    memcpy(expect,guest+pos,n);
    for(int i=0;i<g_ninfl;i++){
        if(g_infl[i].fence<=done)continue;
        uint64_t lo=g_infl[i].lo>a?g_infl[i].lo:a,hi=g_infl[i].hi<a+n?g_infl[i].hi:a+n;
        if(lo<hi)memcpy(expect+(lo-a),g_infl[i].data+(lo-g_infl[i].lo),hi-lo);
    }
    for(int i=0;i<g_nubd;i++){
        uint64_t lo=g_ubd[i].lo>a?g_ubd[i].lo:a,hi=g_ubd[i].hi<a+n?g_ubd[i].hi:a+n;
        if(lo<hi)memcpy(expect+(lo-a),g_ubd[i].p+(lo-g_ubd[i].lo),hi-lo);
    }
    copied=0;snapshots=0;vk_ubd_read(a,n,actual);assert(!memcmp(actual,expect,n));assert(snapshots<=1);
    int pending = g_nubd;
    while (pending && (g_ubd[pending-1].lo >= a+n || g_ubd[pending-1].hi <= a)) --pending;
    size_t full_copied=copied;
    copied=0;snapshots=0;ubd_read_pending(a,n,actual,pending);
    assert(!memcmp(actual,expect,n));assert(snapshots<=1);assert(copied==full_copied);
}
static uint32_t rng=19283;
static unsigned rnd(void){rng=rng*1664525u+1013904223u;return rng>>8;}
int main(void){
    uint64_t a=(uintptr_t)guest;
    memset(guest,1,sizeof guest);
    for(int i=0;i<16;i++)memset(data[i],i+2,sizeof data[i]);
    g_ninfl=2;g_nubd=1;done=1;
    g_infl[0].lo=a;g_infl[0].hi=a+65536;g_infl[0].fence=2;g_infl[0].data=data[0];
    g_infl[1].lo=a;g_infl[1].hi=a+65536;g_infl[1].fence=3;g_infl[1].data=data[1];
    g_ubd[0].lo=a+64;g_ubd[0].hi=a+128;g_ubd[0].p=data[2];
    compare(0,65536);
    printf("64 KiB read, copied bytes=%zu\n",copied);fflush(stdout);
    assert(copied==65536+64);
    // Completed covering write cannot override current guest bytes.
    done=3;compare(0,65536);
    assert(copied==65536+64);
    // Later partial in-flight update must still be applied, but a recent
    // earlier covering update makes the initial guest read redundant.
    done=1;g_infl[1].lo=a+32;g_infl[1].hi=a+96;compare(0,65536);
    assert(copied==65536+128);
    // A covering write already completed at the snapshot is not reusable.
    done=2;compare(0,65536);assert(copied==65536+128);
    // A cover outside the bounded eight-entry probe must use exact fallback.
    done=1;g_ninfl=10;
    for(int i=1;i<10;i++){
        g_infl[i].lo=a+128*i;g_infl[i].hi=a+128*i+64;g_infl[i].fence=i+2;g_infl[i].data=data[i];
    }
    compare(0,65536);assert(copied==2*65536+10*64);
    g_ninfl=2;g_infl[1].fence=3;g_infl[1].data=data[1];
    // Latest covering landed update plus deferred partial overlap, offset read.
    g_infl[1].lo=a;g_infl[1].hi=a+65536;compare(16,256);assert(copied==320);
    for(int t=0;t<10000;t++){
        g_ninfl=rnd()%16;g_nubd=rnd()%8;done=rnd()%20;
        for(int i=0;i<g_ninfl;i++){
            unsigned lo=rnd()%65536,n=1+rnd()%(65536-lo);
            g_infl[i].lo=a+lo;g_infl[i].hi=a+lo+n;g_infl[i].fence=i+1;g_infl[i].data=data[i];
        }
        for(int i=0;i<g_nubd;i++){
            unsigned lo=rnd()%65536,n=1+rnd()%(65536-lo);
            g_ubd[i].lo=a+lo;g_ubd[i].hi=a+lo+n;g_ubd[i].p=data[i+8];
        }
        unsigned lo=rnd()%65536;compare(lo,1+rnd()%(65536-lo));
    }
    puts("10000 ordered overlay comparisons PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(code)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
