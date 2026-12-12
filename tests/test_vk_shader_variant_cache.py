"""Keep exact shader variants beyond the inline cache and reject null modules."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/'nxnative/dm/android'

class ShaderVariantCache(unittest.TestCase):
    def test_actual_cache_overflow_and_negative_entries(self):
        src=(A/'gfx_vk_shader.c').read_text()
        start=src.index('struct vk_shader_variant_extra {')
        end=src.index('static VkShaderModule vk_shader_module_(',start)
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <assert.h>
typedef uintptr_t VkShaderModule;
#define VK_NULL_HANDLE 0
#define VKLOG(...) ((void)0)
typedef struct {
    VkShaderModule mod;
    struct {uint64_t um,im,r32;uint32_t xo;int fd;VkShaderModule mod;} var[8];int nvar;
    struct vk_shader_variant_extra *extra_variants;
} vkshader_t;
static struct {int dev;} V;
static int fail,destroyed;
static void vkDestroyShaderModule(int dev,VkShaderModule m,void *a){(void)dev;(void)a;assert(m==200);++destroyed;}
static void *mock_malloc(size_t n){return fail?NULL:malloc(n);}
#define malloc mock_malloc
'''+src[start:end]+r'''
int main(void){
    vkshader_t s={.mod=99};VkShaderModule m=0;
    for(int i=0;i<12;i++)assert(shader_variant_publish(&s,1ull<<i,2,3,4,5,100+i)==(VkShaderModule)(100+i));
    assert(s.nvar==8);
    for(int i=0;i<12;i++){assert(shader_variant_find(&s,1ull<<i,2,3,4,5,&m));assert(m==(VkShaderModule)(100+i));}
    assert(!shader_variant_find(&s,1,2,3,4,6,&m));
    assert(!shader_variant_publish(&s,8,9,0,0,1,0));
    assert(shader_variant_find(&s,8,9,0,0,1,&m)&&!m);
    fail=1;assert(!shader_variant_publish(&s,0,0,0,0,0,200)&&destroyed==1);
    assert(!shader_variant_publish(&s,0,0,0,0,0,s.mod)&&destroyed==1);
    assert(!shader_variant_find(&s,0,0,0,0,0,&m));
    while(s.extra_variants){struct vk_shader_variant_extra *v=s.extra_variants;s.extra_variants=v->next;free(v);}
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_variant_and_compute_integration(self):
        s=(A/'gfx_vk_shader.c').read_text()
        self.assertIn('if (fd || dual || typed || position) xo &= ~(1u << 31)',s)
        self.assertIn('shader_variant_find(s,um,im,r32,xo,variant,&cached)',s)
        self.assertIn('shader_variant_publish(s,um,im,r32,xo,variant,VK_NULL_HANDLE)',s)
        e=(A/'gfx_vk_exec.c').read_text().split('static VkPipeline compute_build(',1)[1].split('// Record a small set',1)[0]
        self.assertLess(e.index('if (!ci.stage.module)'),e.index('vkCreateComputePipelines'))
        self.assertIn('build_end(bs);return (VkPipeline)1;',e)
