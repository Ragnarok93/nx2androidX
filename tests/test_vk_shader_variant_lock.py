"""Variant compilation retains a single owner without holding the base registry mutex."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class ShaderVariantLock(unittest.TestCase):
    def test_single_owner_and_registry_availability(self):
        source=(A/"gfx_vk_shader.c").read_text()
        a=source.index("static VkShaderModule vk_shader_module_(",source.index("VkShaderModule vk_shader_module(vkshader_t *s"))
        body=source[a:source.index("\n}",a)+2]
        code=(A/'gfx_vk_spv_position.h').read_text().replace('#pragma once','')+r'''
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
#include <pthread.h>
#include <errno.h>
typedef uintptr_t VkShaderModule;
#define VK_NULL_HANDLE 0
#define VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO 1
#define VKLOG(...) ((void)0)
enum {SPVI_R32=4};
typedef struct {int type;void *next;unsigned flags;size_t size;const uint32_t *words;} VkShaderModuleCreateInfo;
typedef struct {uint16_t binding;} Bind;
typedef struct {int stage,depth_repl,nbind;uint64_t key,float_outputs_cache;VkShaderModule mod;uint32_t *spv,nspv;Bind b[64];int published;VkShaderModule variant;} vkshader_t;
static struct {int dev;} V;
static pthread_mutex_t g_sh_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_variant_mu=PTHREAD_MUTEX_INITIALIZER;
static unsigned creates,registry_available;
static int shader_variant_find(vkshader_t *s,uint64_t u,uint64_t i,uint64_t r,uint32_t x,int f,VkShaderModule *m){(void)u;(void)i;(void)r;(void)x;(void)f;if(!__atomic_load_n(&s->published,__ATOMIC_ACQUIRE))return 0;*m=s->variant;return 1;}
static VkShaderModule shader_variant_publish(vkshader_t *s,uint64_t u,uint64_t i,uint64_t r,uint32_t x,int f,VkShaderModule m){(void)u;(void)i;(void)r;(void)x;(void)f;assert(pthread_mutex_trylock(&g_variant_mu)==EBUSY);assert(!__atomic_load_n(&s->published,__ATOMIC_RELAXED));s->variant=m;__atomic_store_n(&s->published,1,__ATOMIC_RELEASE);return m;}
static uint32_t *words(uint32_t *n,uint32_t tag){*n=1;uint32_t *p=malloc(4);assert(p);*p=tag;return p;}
static int nx_spv_float_outputs_cached(uint64_t *cache,const uint32_t *w,uint32_t n,uint32_t *out){assert(cache&&w&&n);*out=255;return 1;}
static VkShaderModule alt_module(vkshader_t *s){return s->mod;}
static uint32_t *spv_int_images(const uint32_t *w,uint32_t n,const uint16_t *b,const uint8_t *k,int nb,uint32_t *on){assert(w&&n&&b&&k&&nb);return words(on,2);}
static uint32_t *spv_add_outputs(const uint32_t *w,uint32_t n,uint32_t x,uint32_t *on){assert(w&&n&&x);return words(on,3);}
static uint32_t *spv_vs_init(const uint32_t *w,uint32_t n,uint32_t *on){assert(w&&n);return words(on,*w);}
static uint32_t *spv_frag_depth(const uint32_t *w,uint32_t n,uint32_t *on){assert(w&&n);return words(on,4);}
static uint32_t *spv_dual(const uint32_t *w,uint32_t n,uint32_t *on){assert(w&&n);return words(on,5);}
static uint32_t *nx_spv_fout_retype(const uint32_t *w,uint32_t n,uint32_t u,uint32_t i,size_t *on,char *why,size_t cap){assert(w&&n&&(u||i)&&why&&cap);uint32_t len;uint32_t *p=words(&len,6);*on=len;return p;}
static int vkCreateShaderModule(int dev,const VkShaderModuleCreateInfo *ci,void *alloc,VkShaderModule *m){(void)dev;assert(!alloc&&ci->size==4);++creates;int r=pthread_mutex_trylock(&g_sh_mu);if(!r){++registry_available;pthread_mutex_unlock(&g_sh_mu);}else assert(r==EBUSY);*m=100+*ci->words;return 0;}
''' + body + r'''
static uint32_t w=1;static vkshader_t s={.stage=1,.mod=99,.spv=&w,.nspv=1,.nbind=1};
static void *run(void *unused){(void)unused;for(int i=0;i<10000;i++)assert(vk_shader_module_(&s,1,0,0,0,0)==102);return NULL;}
int main(void){pthread_t th[4];for(int i=0;i<4;i++)assert(!pthread_create(&th[i],NULL,run,NULL));for(int i=0;i<4;i++)assert(!pthread_join(th[i],NULL));printf("40000 requests: %u module creations; registry available during creation: %u\n",creates,registry_available);assert(creates==1&&registry_available==1);vkshader_t neg={.stage=1,.mod=99,.spv=&w,.nspv=1,.nbind=1};assert(!vk_shader_module_(&neg,2,0,0,0,0));assert(!vk_shader_module_(&neg,2,0,0,0,0)&&neg.published);puts("single publication and negative cache PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror","-pthread","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
