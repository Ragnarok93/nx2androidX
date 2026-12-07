"""A completion during the base-memory copy must not drop a known uniform write."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class UniformCompletion(unittest.TestCase):
    def test_completion_after_snapshot(self):
        source = (ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = source.index('static void ubd_read_pending(')
        fn = source[start:source.index('// The last intersecting pending update', start)]
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stddef.h>
#define VKLOG(...) ((void)0)
static uint64_t done, g_ubd_racy;
static unsigned g_ninfl_unused;
static int g_ninfl, g_nubd;
static struct {uint64_t lo,hi,fence;const uint8_t *data;} g_infl[3];
static struct {uint64_t lo,hi;const uint8_t *p;} g_ubd[2];
static uint8_t guest[1024], first[4]={1,2,3,4}, second[2]={8,9};
static int complete_on_copy;
static uint64_t guest_memory_done(void){return done;}
static int vk_gpu_pending(uint64_t a,uint64_t n){(void)a;(void)n;return 0;}
static void *copy_hook(void *d,const void *s,size_t n){
    void *r=memcpy(d,s,n);
    if(s==guest && complete_on_copy){memcpy(guest+4,first,4);done=2;complete_on_copy=0;}
    return r;
}
#define memcpy copy_hook
'''
        cases = r'''
#undef memcpy
int main(void){
    uint64_t a=(uintptr_t)guest;uint8_t out[1024];
    (void)g_ninfl_unused;
    for(unsigned n=16;n<=1024;n*=64){
        memset(guest,0,sizeof guest);done=1;complete_on_copy=1;
        g_ninfl=1;g_infl[0].lo=a+4;g_infl[0].hi=a+8;g_infl[0].fence=2;g_infl[0].data=first;
        g_nubd=1;g_ubd[0].lo=a+6;g_ubd[0].hi=a+8;g_ubd[0].p=second;
        vk_ubd_read(a,n,out);assert(done==2 && !complete_on_copy);
        assert(out[4]==1 && out[5]==2 && out[6]==8 && out[7]==9);
        guest[4]=77;vk_ubd_read(a,n,out);assert(out[4]==77 && out[6]==8);
    }
    g_ninfl=g_nubd=0;vk_ubd_read(a,16,out);assert(out[4]==77);
    // A fully covered deferred read does not touch base memory, but a later
    // overlapping write still wins. The copy hook detects redundant reads.
    g_nubd=2;g_ubd[0].lo=a;g_ubd[0].hi=a+4;g_ubd[0].p=first;
    g_ubd[1].lo=a+1;g_ubd[1].hi=a+3;g_ubd[1].p=second;
    complete_on_copy=1;
    vk_ubd_read(a,4,out);
    assert(complete_on_copy && out[0]==1 && out[1]==8 && out[2]==9 && out[3]==4);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+fn+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-but-set-variable',
                            '-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
