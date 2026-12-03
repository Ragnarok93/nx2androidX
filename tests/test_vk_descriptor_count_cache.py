"""Exercise allocation counts, registry updates and stable-layout lock avoidance."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class DescriptorCountCache(unittest.TestCase):
    def test_count_snapshots_and_lock_avoidance(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        start = source.index('enum { DP_SETS')
        production = source[start:source.index('// ---------------- submissions: begin', start)]
        code = r'''
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
/* Driver allocation and map storage are fixture boundaries. */
typedef uintptr_t VkDescriptorSetLayout,VkDescriptorSet,VkDescriptorPool;
typedef int VkDescriptorType,VkResult;
enum { VK_DESCRIPTOR_TYPE_SAMPLER,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
 VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
 VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC };
enum {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO=1,VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO=2,
 VK_SUCCESS=0,VK_ERROR_OUT_OF_POOL_MEMORY=-1,VK_ERROR_FRAGMENTED_POOL=-2};
typedef struct {VkDescriptorType descriptorType;uint32_t descriptorCount;} VkDescriptorSetLayoutBinding;
typedef struct {VkDescriptorType type;uint32_t count;} VkDescriptorPoolSize;
typedef struct {int sType;void *pNext;unsigned flags,maxSets,poolSizeCount;VkDescriptorPoolSize *pPoolSizes;} VkDescriptorPoolCreateInfo;
typedef struct {int sType;void *pNext;VkDescriptorPool descriptorPool;unsigned descriptorSetCount;VkDescriptorSetLayout *pSetLayouts;} VkDescriptorSetAllocateInfo;
typedef struct {size_t klen;uintptr_t keys[128];void *vals[128];unsigned n;} nvn_hmap;
static void *nvn_hm_get(nvn_hmap *m,const void *key){uintptr_t k;memcpy(&k,key,sizeof k);for(unsigned i=0;i<m->n;i++)if(m->keys[i]==k)return m->vals[i];return NULL;}
static void *nvn_hm_put(nvn_hmap *m,const void *key,void *value){uintptr_t k;memcpy(&k,key,sizeof k);for(unsigned i=0;i<m->n;i++)if(m->keys[i]==k){void *old=m->vals[i];m->vals[i]=value;return old;}assert(m->n<128);m->keys[m->n]=k;m->vals[m->n++]=value;return NULL;}
static struct {int dev;} V;
typedef struct {uint32_t dp_used[9],dp_sets;int dp_counted,dp_cur,ndp,capdp;VkDescriptorPool *dp;} vksub_t;
static _Thread_local vksub_t sub;
static vksub_t *cur(void){return &sub;}
static VkResult vkCreateDescriptorPool(int d,const VkDescriptorPoolCreateInfo *i,void *a,VkDescriptorPool *out){(void)d;(void)i;(void)a;*out=1;return VK_SUCCESS;}
static VkResult vkAllocateDescriptorSets(int d,const VkDescriptorSetAllocateInfo *i,VkDescriptorSet *out){(void)d;(void)i;*out=1;return VK_SUCCESS;}
#define VKCHK(c) assert((c)==VK_SUCCESS)
#define die(...) abort()
static atomic_uint locks;
static int counted_lock(pthread_mutex_t *mu){++locks;return pthread_mutex_lock(mu);}
#define pthread_mutex_lock counted_lock
''' + production + r'''
#undef pthread_mutex_lock
static const VkDescriptorSetLayoutBinding one={VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1}, two={VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,2};
static void add(VkDescriptorSetLayout l,unsigned want){unsigned before=sub.dp_used[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER];assert(vk_alloc_set(l));assert(sub.dp_used[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER]==before+want);}
static void *replace(void *unused){(void)unused;vk_dsl_register(1,&two,1);return NULL;}
int main(void){
    vk_dsl_register(1,&one,1);add(1,1);
    unsigned before=locks;
    for(unsigned i=0;i<1000;i++)add(1,1);
    unsigned repeat=locks-before;printf("stable allocations=1000 registry locks=%u\n",repeat);fflush(stdout);
    assert(!repeat);
    vk_dsl_register(1,&one,1);before=locks;add(1,1);assert(locks==before);
    pthread_t t;assert(!pthread_create(&t,NULL,replace,NULL));assert(!pthread_join(t,NULL));add(1,2);
    add(2,0);vk_dsl_register(2,&one,1);add(2,1);
    for(uintptr_t k=3;k<83;k++)vk_dsl_register(k,(k&1)?&one:&two,1);
    for(uintptr_t k=3;k<83;k++)add(k,(k&1)?1:2);
    for(uintptr_t k=82;k>=3;k--)add(k,(k&1)?1:2);
    for(unsigned i=0;i<g_dsl_need.n;i++)free(g_dsl_need.vals[i]);
    free(sub.dp);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined','-pthread',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
