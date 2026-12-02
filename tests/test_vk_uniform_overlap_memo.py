"""Uniform shadow cache must skip redundant scans without changing binding results."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class UniformOverlapMemo(unittest.TestCase):
    def test_exact_range_and_generation(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        start=source.index('int vk_ubd_shadow(uint64_t a, uint64_t n, VkBuffer *buf, VkDeviceSize *off) {')
        fn=source[start:source.index('\n}',start)+2]
        fixture=r'''
#include <stdint.h>
#include <assert.h>
typedef uint64_t VkBuffer, VkDeviceSize;
static int g_nubd=1; int g_x_noshc;
static uint64_t g_ubd_gen=1,g_ubd_bytes,g_ubd_shadows;
static unsigned scans,copies; static uint64_t lo=100,hi=120;
static struct {struct {struct {uint64_t minUniformBufferOffsetAlignment;} limits;} props;} V;
static int vk_ubd_overlaps(uint64_t a,uint64_t n){scans++;return a<hi&&lo<a+n;}
static void *vk_scratch(uint64_t n,uint64_t al,VkBuffer *b,VkDeviceSize *o){
    static uint8_t storage[64];assert(n<=sizeof storage);(void)al;*b=42;*o=++copies*64;return storage;
}
static void vk_ubd_read(uint64_t a,uint64_t n,uint8_t *d){(void)a;(void)n;(void)d;}
'''
        cases=r'''
int main(void){VkBuffer b=99;VkDeviceSize o=99;
    assert(!vk_ubd_shadow(200,8,&b,&o)); assert(b==99&&o==99);
    for(unsigned i=0;i<100;i++)assert(!vk_ubd_shadow(200,8,&b,&o));
    assert(scans==1);
    assert(vk_ubd_shadow(100,8,&b,&o));assert(b==42&&o==64);
    for(unsigned i=0;i<100;i++)assert(vk_ubd_shadow(100,8,&b,&o));
    assert(scans==2&&copies==1&&o==64);
    lo=200;hi=220;g_ubd_gen++;assert(vk_ubd_shadow(200,8,&b,&o));assert(copies==2);
    assert(!vk_ubd_shadow(100,8,&b,&o));assert(scans==4);
    g_x_noshc=1;assert(vk_ubd_shadow(200,8,&b,&o));assert(copies==3&&scans==5);
    assert(vk_ubd_shadow(200,8,&b,&o));assert(copies==4&&scans==6);
    g_x_noshc=0;g_nubd=0;assert(!vk_ubd_shadow(200,8,&b,&o));assert(scans==6);
    // A colliding address must not reuse a cached positive/negative result.
    g_nubd=1;g_ubd_gen++;assert(vk_ubd_shadow(200,8,&b,&o));
    assert(!vk_ubd_shadow(200+4096,8,&b,&o));
    assert(vk_ubd_shadow(200,8,&b,&o));assert(copies==6);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(fixture+fn+cases)
            exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
