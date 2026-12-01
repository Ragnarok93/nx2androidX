"""Graphics C0 reuse must preserve every byte and exclude mutable compute C0."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class DriverSegmentMemo(unittest.TestCase):
    def test_graphics_c0_reuse_and_invalidation(self):
        s=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        def function(prefix):
            a=s.index(prefix)
            return s[a:s.index("\n}",a)+2]
        segment=function("static void drv_segment(")
        segment=segment.replace("    memset(d, 0, 0x1000);",
                                "    builds++; memset(d, 0, 0x1000);",1)
        declarations="\n".join(l for l in s.splitlines()
            if l.startswith("static struct { uint64_t h, epoch; VkBuffer b;")
            or ("static struct {" in l and ("g_drv_memo[6]" in l or "g_c2_memo[6]" in l)))
        harness=r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_pool_handle.h"
typedef uintptr_t VkBuffer;
typedef uint64_t VkDeviceSize;
static struct {struct {uint64_t addr,size;} ssbo[6][16],ubo[6][16]; uint64_t tex[6][256],img[6][8],samp[6][128]; uint32_t raw_tex[6][256],raw_img[6][8],raw_samp[6][128];} S;
static uint32_t g_dispatch[3],g_draw_binst;
static uint64_t g_set_epoch=1,g_bind_gen[6];
static int g_x_nodrvc,g_x_setverify;
static struct {struct {struct {uint64_t minUniformBufferOffsetAlignment;} limits;} props;} V={{{256}}};
static unsigned builds,allocs;
static uint8_t scratch[128][4096];
static void *vk_scratch(size_t n,uint64_t align,VkBuffer *buf,VkDeviceSize *off){
    assert(n==4096&&align==256&&allocs<128);
    *buf=1;*off=allocs*4096;return scratch[allocs++];
}
enum {DRVC=1024};
'''+declarations+"\n"+segment+"\n"+function("static inline uint64_t fnv(")+"\n"+function("static void drv_shared(")+r'''
static void verify(int st,int bank,int dyn){
    VkBuffer b;VkDeviceSize o;uint8_t d[4096];
    drv_shared(st,bank,&b,&o,dyn);
    unsigned before=builds;drv_segment(st,bank,d,dyn);builds=before;
    assert(b==1&&!memcmp(d,scratch[o/4096],4096));
}
int main(void){
    S.ssbo[0][2].addr=0x123456789;S.ssbo[0][2].size=4096;g_bind_gen[0]++;
    verify(0,0,0);unsigned before=builds;
    for(int i=0;i<100;i++)verify(0,0,i%2);
    printf("repeat builds=%u\n",builds-before);fflush(stdout);assert(builds==before);
    g_draw_binst=7;verify(0,0,0);assert(builds==before+1);
    S.ssbo[0][2].addr+=16;g_bind_gen[0]++;verify(0,0,0);
    verify(1,0,0);verify(2,0,0);
    S.ubo[5][1].addr=0x5432;verify(5,0,0);g_dispatch[0]=8;verify(5,0,0);
    S.ubo[5][1].addr++;verify(5,0,0);
    S.tex[0][4]=0x100001;g_bind_gen[0]++;
    verify(0,1,0);verify(0,1,1);verify(0,1,0);
    S.raw_tex[0][4]=(3u<<20)|7;
    S.tex[0][4]=vk_pool_local_handle(S.raw_tex[0][4],0x100000,0);
    S.raw_img[0][0]=9; S.img[0][0]=vk_pool_local_handle(9,0x100000,0);
    g_bind_gen[0]++;
    uint8_t c2[4096]; uint64_t word;
    drv_segment(0,1,c2,0);
    memcpy(&word,c2+0x20+4*8,8);assert(word==S.raw_tex[0][4]);
    memcpy(&word,c2+0x120,8);assert(word==9);
    drv_segment(0,1,c2,1);
    memcpy(&word,c2+0x20+4*8,8);assert(word==((4u<<20)|4));
    verify(0,1,0);verify(0,1,1);
    g_set_epoch++;verify(0,0,0);before=builds;
    g_x_setverify=1;verify(0,0,0);assert(builds==before+1);g_x_setverify=0;
    g_x_nodrvc=1;before=builds;verify(0,0,0);assert(builds==before+1);g_x_nodrvc=0;
    puts("graphics driver segment equivalence PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            c=Path(d)/"memo.c";c.write_text(harness);exe=c.with_suffix("")
            subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror",
                            "-I",str(ROOT/"nxnative/dm/android"),str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
