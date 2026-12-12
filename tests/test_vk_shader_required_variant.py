"""A failed required image rewrite cannot substitute an incompatible base shader."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class RequiredVariant(unittest.TestCase):
    def test_real_module_dispatch(self):
        s=(A/'gfx_vk_shader.c').read_text()
        sig='static VkShaderModule vk_shader_module_(vkshader_t *s,'
        start=s.index(sig,s.index('VkShaderModule vk_shader_module(vkshader_t *s'))
        body=s[start:s.index('// Static support, zero',start)]
        code=(A/'gfx_vk_spv_position.h').read_text().replace('#pragma once','')+r'''
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <assert.h>
#include <pthread.h>
typedef uintptr_t VkShaderModule;
#define VK_NULL_HANDLE 0
#define VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO 1
#define VKLOG(...) ((void)0)
enum {SPVI_R32=4};
typedef struct {int type;void *next;unsigned flags;size_t size;const uint32_t *words;} VkShaderModuleCreateInfo;
typedef struct {uint16_t binding;} Bind;
typedef struct {int stage,depth_repl,nbind;uint64_t key,float_outputs_cache;VkShaderModule mod;uint32_t *spv,nspv;Bind b[64];} vkshader_t;
static struct {int dev;} V;
static pthread_mutex_t g_sh_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_variant_mu=PTHREAD_MUTEX_INITIALIZER;
static int fail,depth_calls,create_calls,alt_calls,typed_calls;
static VkShaderModule published;
static int shader_variant_find(vkshader_t *s,uint64_t u,uint64_t i,uint64_t r,uint32_t x,int f,VkShaderModule *m){
    (void)s;(void)u;(void)i;(void)r;(void)x;(void)f;(void)m;return 0;
}
static VkShaderModule shader_variant_publish(vkshader_t *s,uint64_t u,uint64_t i,uint64_t r,uint32_t x,int f,VkShaderModule m){
    (void)s;(void)u;(void)i;(void)r;(void)x;(void)f;return published=m;
}
static uint32_t *words(uint32_t *n,uint32_t tag){*n=1;uint32_t *p=malloc(4);assert(p);*p=tag;return p;}
static int nx_spv_float_outputs_cached(uint64_t *cache,const uint32_t *w,uint32_t n,uint32_t *out){assert(cache&&w&&n);if(fail==4)return 0;*out=255;return 1;}
static VkShaderModule alt_module(vkshader_t *s){++alt_calls;return s->mod;}
static uint32_t *spv_int_images(const uint32_t *w,uint32_t n,const uint16_t *b,const uint8_t *k,int nb,uint32_t *on){
    assert(w&&n&&b&&k&&nb);++typed_calls;return fail==1?NULL:words(on,2);
}
static uint32_t *spv_add_outputs(const uint32_t *w,uint32_t n,uint32_t x,uint32_t *on){
    assert(w&&n&&x);return words(on,3);
}
static uint32_t *spv_vs_init(const uint32_t *w,uint32_t n,uint32_t *on){assert(w&&n);return words(on,*w);}
static uint32_t *spv_frag_depth(const uint32_t *w,uint32_t n,uint32_t *on){
    assert(w&&n);++depth_calls;return fail==2?NULL:words(on,4);
}
static uint32_t *spv_dual(const uint32_t *w,uint32_t n,uint32_t *on){assert(w&&n);return words(on,5);}
static uint32_t *nx_spv_fout_retype(const uint32_t *w,uint32_t n,uint32_t u,uint32_t i,size_t *on,char *why,size_t cap){
    assert(w&&n&&(u||i)&&why&&cap);uint32_t len;uint32_t *p=words(&len,6);*on=len;return p;
}
static int vkCreateShaderModule(int dev,const VkShaderModuleCreateInfo *ci,void *alloc,VkShaderModule *m){
    (void)dev;assert(!alloc&&ci->size==4);
    assert(!pthread_mutex_trylock(&g_sh_mu));pthread_mutex_unlock(&g_sh_mu);
    ++create_calls;if(fail==3)return -1;*m=100+*ci->words;return 0;
}
'''+body+r'''
int main(void){
    uint32_t w=1;vkshader_t s={.stage=1,.mod=99,.spv=&w,.nspv=1,.nbind=1};
    assert(vk_shader_module_(&s,0,0,0,0,0)==99);
    fail=1;assert(!vk_shader_module_(&s,1,0,0,0,0)&&!published&&!create_calls);
    assert(!vk_shader_module_(&s,0,1,0,0,0)&&!published);
    assert(!vk_shader_module_(&s,0,0,1,0,0)&&!published);
    fail=2;assert(vk_shader_module_(&s,1,0,0,0,1)==102&&depth_calls==1);
    assert(vk_shader_module_(&s,0,0,0,0,1)==99);
    assert(vk_shader_module_(&s,0,0,0,0,3)==105);
    fail=3;assert(!vk_shader_module_(&s,1,0,0,0,0)&&!published);
    assert(vk_shader_module_(&s,0,0,0,0,1)==99);
    fail=0;assert(vk_shader_module_(&s,0,0,1,1u<<31,0)==102&&!alt_calls);
    assert(!vk_shader_module_(&s,2,0,0,0,0));
    fail=4;int before=create_calls;assert(!vk_shader_module_(&s,0,0,0,0,1<<8)&&create_calls==before);
    fail=0;assert(vk_shader_module_(&s,0,0,0,0,1<<8)==106);
    s.spv=NULL;assert(!vk_shader_module_(&s,1,0,0,0,0));
    assert(!vk_shader_module_(&s,0,0,0,0,1<<8));
    assert(vk_shader_module_(&s,0,0,0,0,0)==99);
    for (int stage=0;stage<=2;stage+=2) {
        s.stage=stage;
        assert(!vk_shader_module_(&s,0,0,0,0,1<<2)); // depth remap
        assert(!vk_shader_module_(&s,0,0,0,0,0x1ffe<<2)); // selector map
        assert(vk_shader_module_(&s,0,0,0,0,0)==99);
        s.spv=&w; // malformed module cannot fall back to untransformed Position
        assert(!vk_shader_module_(&s,0,0,0,1u<<31,1<<2)&&!alt_calls);
        s.spv=NULL;
    }
    assert(typed_calls>=5);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
