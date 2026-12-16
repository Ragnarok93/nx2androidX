"""Exercise the production uniform shadow lookup, direct range and overlay fallback."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class UniformOverlapMemo(unittest.TestCase):
    def test_exact_range_and_generation(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        start=source.index('static int vk_ubd_newest_overlap(')
        search=source[start:source.index('\n}',start)+2]
        start=source.index('int vk_ubd_shadow(uint64_t a, uint64_t n, VkBuffer *buf, VkDeviceSize *off) {')
        fn=source[start:source.index('\n}',start)+2]
        fixture=r'''
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include "gfx_vk_ubd_changes.h"
static vk_ubd_changes g_ubd_changes;
typedef uint64_t VkBuffer, VkDeviceSize;
typedef struct {uint64_t lo,hi; VkBuffer sb; VkDeviceSize so; const uint8_t *p; uint8_t *own;} ubd_t;
static ubd_t g_ubd[4]; static int g_nubd=1; int g_x_noshc;
static uint64_t g_ubd_gen=1,g_ubd_bytes,g_ubd_shadows;
static unsigned scans,copies;
static int overlay_pending;
static struct {struct {struct {uint64_t minUniformBufferOffsetAlignment;} limits;} props;} V={{{16}}};
#define vk_ubd_newest_overlap actual_overlap
'''
        middle=r'''
#undef vk_ubd_newest_overlap
static int vk_ubd_newest_overlap(uint64_t a,uint64_t n){scans++;return actual_overlap(a,n);}
static void *vk_scratch(uint64_t n,uint64_t al,VkBuffer *b,VkDeviceSize *o){
    static uint8_t storage[64];assert(n<=sizeof storage);(void)al;*b=42;*o=++copies*64;return storage;
}
static void ubd_read_pending(uint64_t a,uint64_t n,uint8_t *d,int pending){(void)a;overlay_pending=pending;memset(d,0,n);}
'''
        cases=r'''
int main(void){VkBuffer b=99;VkDeviceSize o=99;
    g_ubd[0]=(ubd_t){.lo=100,.hi=164,.sb=77,.so=32};
    assert(!vk_ubd_shadow(200,8,&b,&o)); assert(b==99&&o==99);
    for(unsigned i=0;i<100;i++)assert(!vk_ubd_shadow(200,8,&b,&o));
    assert(scans==1);
    assert(vk_ubd_shadow(100,8,&b,&o));assert(b==77&&o==32&&copies==0);
    for(unsigned i=0;i<100;i++)assert(vk_ubd_shadow(100,8,&b,&o));
    assert(scans==2&&copies==0&&o==32);
    assert(vk_ubd_shadow(116,8,&b,&o));assert(b==77&&o==48&&copies==0);
    assert(vk_ubd_shadow(104,8,&b,&o));assert(b==42&&copies==1);
    assert(vk_ubd_shadow(160,8,&b,&o));assert(b==42&&copies==2);
    g_ubd[1]=(ubd_t){.lo=102,.hi=104,.sb=88,.so=64};
    g_ubd[2]=(ubd_t){.lo=300,.hi=308,.sb=90,.so=64};g_nubd=3;g_ubd_gen++;
    assert(vk_ubd_shadow(100,8,&b,&o));assert(b==42&&copies==3&&overlay_pending==2);
    g_ubd[2]=(ubd_t){.lo=100,.hi=108,.sb=89,.so=80};g_nubd=3;g_ubd_gen++;
    assert(vk_ubd_shadow(100,8,&b,&o));assert(b==89&&o==80&&copies==3);
    g_x_noshc=1;assert(vk_ubd_shadow(100,8,&b,&o));assert(b==42&&copies==4);
    assert(vk_ubd_shadow(100,8,&b,&o));assert(copies==5);
    g_x_noshc=0;g_nubd=0;g_ubd_gen++;assert(!vk_ubd_shadow(100,8,&b,&o));
    g_nubd=1;g_ubd_gen++;assert(vk_ubd_shadow(100,8,&b,&o));assert(b==77&&copies==5);
    assert(!vk_ubd_shadow(100+4096,8,&b,&o));
    assert(vk_ubd_shadow(100,8,&b,&o));assert(b==77&&copies==5);
    assert(g_ubd_bytes==40&&g_ubd_shadows==5);
    // Unrelated writes do not force a full scan for negative and direct
    // results. Materialized copies must still be regenerated.
    assert(!vk_ubd_shadow(200,8,&b,&o));
    assert(vk_ubd_shadow(100,8,&b,&o)&&b==77);
    unsigned before=scans;
    g_ubd[1]=(ubd_t){.lo=500,.hi=508,.sb=90,.so=64};g_nubd=2;
    vk_ubd_change_record(&g_ubd_changes,++g_ubd_gen,500,8);
    assert(!vk_ubd_shadow(200,8,&b,&o));
    assert(vk_ubd_shadow(100,8,&b,&o)&&b==77&&scans==before);
    g_ubd[1]=(ubd_t){.lo=100,.hi=108,.sb=91,.so=96};
    vk_ubd_change_record(&g_ubd_changes,++g_ubd_gen,100,8);
    assert(vk_ubd_shadow(100,8,&b,&o)&&b==91&&scans==before+1);
    // Missing generation means landing/reset, not an unrelated write.
    ++g_ubd_gen;g_nubd=1;
    assert(vk_ubd_shadow(100,8,&b,&o)&&b==77&&scans==before+2);
    assert(vk_ubd_shadow(104,8,&b,&o)&&b==42);
    unsigned prior_copies=copies;
    vk_ubd_change_record(&g_ubd_changes,++g_ubd_gen,500,8);
    assert(vk_ubd_shadow(104,8,&b,&o)&&b==42&&copies==prior_copies+1);
    // Page-strided negative lookups formerly displaced this mutable
    // overlay on every call, even in one unchanged revision.
    prior_copies=copies;
    for(unsigned i=1;i<=16;i++) {
        assert(!vk_ubd_shadow(104+i*4096,8,&b,&o));
        assert(vk_ubd_shadow(104,8,&b,&o)&&copies==prior_copies);
    }
    assert(actual_overlap(100,0)==-1&&actual_overlap(UINT64_MAX-3,8)==-1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(fixture+search+middle+fn+cases)
            exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
