"""Published variants are immutable and readers need no compilation lock on hits."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"
class ShaderVariantPublication(unittest.TestCase):
    def test_concurrent_inline_and_overflow_publication(self):
        source=(A/"gfx_vk_shader.c").read_text()
        a=source.index("struct vk_shader_variant_extra {")
        b=source.index("static VkShaderModule vk_shader_module_(",a)
        helpers=source[a:b]
        start=source.index("    xo &= ~(1u << 31);",source.index("static VkShaderModule vk_shader_module_(",source.index("VkShaderModule vk_shader_module(vkshader_t *s")))
        start=source.index("\n",start)+1
        lookup=source[start:source.index("    uint16_t bind[64]",start)]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sched.h>
typedef uintptr_t VkShaderModule;
#define VK_NULL_HANDLE 0
#define VKLOG(...) ((void)0)
typedef struct {VkShaderModule mod;struct {uint64_t um,im,r32;uint32_t xo;int fd;VkShaderModule mod;} var[8];int nvar;struct vk_shader_variant_extra *extra_variants;} vkshader_t;
static struct {int dev;} V;
static void vkDestroyShaderModule(int dev,VkShaderModule m,void *a){(void)dev;(void)m;(void)a;abort();}
static pthread_mutex_t g_variant_mu=PTHREAD_MUTEX_INITIALIZER;
static atomic_uint locks,builds;
static int counted_lock(pthread_mutex_t *mu){atomic_fetch_add(&locks,1);return pthread_mutex_lock(mu);}
#define pthread_mutex_lock counted_lock
''' + helpers + r'''
static VkShaderModule get(vkshader_t *s,uint64_t um,uint64_t im,uint64_t r32,uint32_t xo,int variant){
''' + lookup + r'''
    atomic_fetch_add(&builds,1);
    VkShaderModule m=shader_variant_publish(s,um,im,r32,xo,variant,um%13==0?0:um+100);
    pthread_mutex_unlock(&g_variant_mu);return m;
}
static vkshader_t s={.mod=99};
static void *read_cached(void *arg){(void)arg;for(int i=0;i<10000;i++){assert(get(&s,1,2,3,4,5)==101);assert(!get(&s,13,2,3,4,5));}return NULL;}
static void *race(void *arg){(void)arg;for(unsigned k=1;k<=256;k++){assert(get(&s,k,2,3,4,5)==(k%13==0?0:k+100));if(k%7==0)sched_yield();}return NULL;}
int main(void){assert(get(&s,1,2,3,4,5)==101);assert(!get(&s,13,2,3,4,5));unsigned before=atomic_load(&locks);read_cached(NULL);printf("20000 hits: %u lock acquisitions\n",atomic_load(&locks)-before);fflush(stdout);assert(atomic_load(&locks)==before);pthread_t workers[4];for(int i=0;i<4;i++)assert(!pthread_create(&workers[i],NULL,race,NULL));for(int i=0;i<4;i++)assert(!pthread_join(workers[i],NULL));assert(atomic_load(&builds)==256);assert(s.nvar==8);for(unsigned k=1;k<=256;k++){VkShaderModule m=99;assert(shader_variant_find(&s,k,2,3,4,5,&m)&&m==(k%13==0?0:k+100));}while(s.extra_variants){struct vk_shader_variant_extra *v=s.extra_variants;s.extra_variants=v->next;free(v);}puts("256 unique publications, concurrent inline/overflow reads, negative entries PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror","-pthread","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
