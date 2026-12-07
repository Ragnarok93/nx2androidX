"""Retired uniform overlays must not be scanned repeatedly on the read hot path."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
class UniformRetiredPrefix(unittest.TestCase):
    def test_retired_prefix_and_ordered_pending_overlays(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        start=source.index('static void ubd_read_pending(')
        fn=source[start:source.index('// The last intersecting pending update',start)]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#define VKLOG(...) do { (void)cov; } while(0)
static uint64_t done, g_ubd_racy;
static unsigned snapshots,probes;
static int g_ninfl, g_nubd;
typedef struct {uint64_t lo,hi,fence;const uint8_t *data;} infl_t;
static infl_t infl[4096];
static infl_t *counted_infl(void){++probes;return infl;}
#define g_infl counted_infl()
static struct {uint64_t lo,hi;const uint8_t *p;} g_ubd[8];
static uint8_t guest[256],data[16][256],actual[256],expect[256];
static uint64_t guest_memory_done(void){snapshots++;return done;}
static int vk_gpu_pending(uint64_t a,uint64_t n){(void)a;(void)n;return 0;}
'''+fn+r'''
#undef g_infl
static unsigned compare(unsigned pos,unsigned n){
    uint64_t a=(uintptr_t)guest+pos;
    memcpy(expect,guest+pos,n);
    for(int i=0;i<g_ninfl;i++){
        if(infl[i].fence<=done)continue;
        uint64_t lo=infl[i].lo>a?infl[i].lo:a,hi=infl[i].hi<a+n?infl[i].hi:a+n;
        if(lo<hi)memcpy(expect+(lo-a),infl[i].data+(lo-infl[i].lo),hi-lo);
    }
    for(int i=0;i<g_nubd;i++){
        uint64_t lo=g_ubd[i].lo>a?g_ubd[i].lo:a,hi=g_ubd[i].hi<a+n?g_ubd[i].hi:a+n;
        if(lo<hi)memcpy(expect+(lo-a),g_ubd[i].p+(lo-g_ubd[i].lo),hi-lo);
    }
    probes=snapshots=0;vk_ubd_read(a,n,actual);assert(!memcmp(actual,expect,n));assert(snapshots<=1);return probes;
}
static uint32_t rng=19283;
static unsigned rnd(void){rng=rng*1664525u+1013904223u;return rng>>8;}
int main(void){
    uint64_t a=(uintptr_t)guest;
    memset(guest,1,sizeof guest);for(int i=0;i<16;i++)memset(data[i],i+2,sizeof data[i]);
    g_ninfl=4096;for(int i=0;i<g_ninfl;i++)infl[i]=(infl_t){a+16,a+32,(uint64_t)i/4+1,data[i%16]};
    done=1024;unsigned all=compare(0,64);printf("all retired: %u accesses\n",all);fflush(stdout);
    assert(all<=4);
    done=1023;unsigned mixed=compare(0,64);printf("4092 retired + 4 pending: %u accesses\n",mixed);assert(mixed<64);
    done=0;compare(0,64);
    for(int t=0;t<10000;t++){
        g_ninfl=rnd()%64;g_nubd=rnd()%8;done=rnd()%20;
        for(int i=0;i<g_ninfl;i++){
            unsigned lo=rnd()%256,n=1+rnd()%(256-lo);
            infl[i]=(infl_t){a+lo,a+lo+n,(uint64_t)i/4+1,data[i%16]};
        }
        for(int i=0;i<g_nubd;i++){
            unsigned lo=rnd()%256,n=1+rnd()%(256-lo);
            g_ubd[i].lo=a+lo;g_ubd[i].hi=a+lo+n;g_ubd[i].p=data[i+8];
        }
        unsigned lo=rnd()%256;compare(lo,1+rnd()%(256-lo));
    }
    puts("10000 ordered overlay comparisons PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
