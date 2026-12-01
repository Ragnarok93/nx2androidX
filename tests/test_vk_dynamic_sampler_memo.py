"""Exercise the production dynamic sampler branch and sampler memo."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
class DynamicSamplerMemo(unittest.TestCase):
    def test_dynamic_slots_reuse_and_registration_invalidation(self):
        s=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        a=s.index("static VkSampler samp_cached(")
        cached=s[a:s.index("\n}",a)+2]
        a=s.index("if (b->kind == RK_SAMPD) {")
        a=s.index("\n",a)+1
        b=s.index("} else {",a)
        branch=s[a:b]
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_pool_handle.h"
typedef uintptr_t VkSampler;
#define VK_NULL_HANDLE 0
uint64_t g_samp_gen=1;
static unsigned calls;
static VkSampler registered[64];
VkSampler vk_samp_by_id(int sid){calls++;return sid>0&&sid<64?registered[sid]:0;}
VkSampler vk_samp_by_id_nearest(int sid){return vk_samp_by_id(sid);}
VkSampler vk_samp_at(int sid,uint64_t seq,int nearest,char *desc,size_t n,int *caps){
    (void)seq;(void)nearest;(void)desc;(void)n;(void)caps;return vk_samp_by_id(sid);}
VkSampler vk_dummy_sampler(void){return 999;}
static struct {uint64_t samp[6][128],tex[6][256];} S;
'''+cached+r'''
static VkSampler slot(int st,int k,int dynslots){
    struct {VkSampler sampler;} v,*di=&v;
'''+branch+r'''
    return di->sampler;
}
int main(void){
    (void)samp_cached;
    registered[3]=31;registered[5]=51;S.samp[0][0]=3ull<<20;
    S.tex[0][0]=5ull<<20;S.tex[0][1]=vk_pool_local_handle((5u<<20)|1,0x100000,0);
    for(int i=0;i<100;i++){assert(slot(0,0,1)==31);assert(slot(0,1,1)==51);}
    printf("registry lookups=%u\n",calls);fflush(stdout);assert(calls==2);
    registered[3]=32;__atomic_fetch_add(&g_samp_gen,1,__ATOMIC_RELEASE);
    assert(slot(0,0,1)==32&&calls==3);
    assert(slot(0,0,0)==999&&calls==3);assert(slot(0,2,1)==999&&calls==3);
    S.samp[0][2]=7ull<<20;assert(slot(0,2,1)==999&&calls==4);
    registered[7]=71;__atomic_fetch_add(&g_samp_gen,1,__ATOMIC_RELEASE);
    assert(slot(0,2,1)==71&&calls==5);
}
'''
        with tempfile.TemporaryDirectory() as d:
            c=Path(d)/"sampler.c";c.write_text(code);exe=c.with_suffix("")
            subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror",
                            "-I",str(ROOT/"nxnative/dm/android"),str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
