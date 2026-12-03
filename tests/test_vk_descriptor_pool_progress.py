"""Pool allocation must make progress or report a bounded failure."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
DM=ROOT/'nxnative/dm'
CORE=DM/'android/gfx_vk_core.c'

class DescriptorPoolProgress(unittest.TestCase):
    def test_actual_allocator(self):
        s=CORE.read_text()
        caps=s[s.index('enum { DP_SETS ='):s.index('static nvn_hmap g_dsl_need')]
        start=s.index('VkDescriptorSet vk_alloc_set(')
        fn=s[start:s.index('\n}',start)+2]
        code=r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <setjmp.h>
#include <assert.h>
#include <stdarg.h>
'''+caps+r'''
typedef struct {VkDescriptorPool *dp;int ndp,capdp,dp_cur,dp_counted;uint32_t dp_used[9],dp_sets;} vksub_t;
static vksub_t slot;
static vksub_t *cur(void){return &slot;}
static struct {VkDevice dev;} V;
static uint32_t needs[9];
static int create_calls,alloc_calls,fail_next,fail_all,fail_meta;
static jmp_buf escaped;
static void die(const char *fmt,...){(void)fmt;longjmp(escaped,1);}
static void vk_dsl_counts(VkDescriptorSetLayout l,uint32_t counts[9]){(void)l;memcpy(counts,needs,sizeof needs);}
static VkResult vkCreateDescriptorPool(VkDevice dev,const VkDescriptorPoolCreateInfo *pi,const VkAllocationCallbacks *a,VkDescriptorPool *out){
    (void)dev;(void)a;assert(pi->maxSets==DP_SETS);*out=(VkDescriptorPool)(uintptr_t)++create_calls;return VK_SUCCESS;
}
static VkResult vkAllocateDescriptorSets(VkDevice dev,const VkDescriptorSetAllocateInfo *ai,VkDescriptorSet *out){
    (void)dev;assert(ai->descriptorPool);++alloc_calls;
    if(fail_all||fail_next){fail_next=0;return VK_ERROR_OUT_OF_POOL_MEMORY;}
    *out=(VkDescriptorSet)(uintptr_t)alloc_calls;return VK_SUCCESS;
}
static void *test_realloc(void *p,size_t n){return fail_meta?NULL:realloc(p,n);}
#define realloc test_realloc
#define VKCHK(x) assert((x)==VK_SUCCESS)
'''+fn+r'''
static void reset(void){free(slot.dp);memset(&slot,0,sizeof slot);slot.dp_counted=-1;memset(needs,0,sizeof needs);create_calls=alloc_calls=fail_next=fail_all=fail_meta=0;}
int main(void){
    reset();needs[VK_DESCRIPTOR_TYPE_SAMPLER]=DP_CAP[VK_DESCRIPTOR_TYPE_SAMPLER]+1;
    if(!setjmp(escaped)){vk_alloc_set(0);assert(0);}
    assert(!create_calls&&!alloc_calls&&!slot.dp);
    reset();needs[VK_DESCRIPTOR_TYPE_SAMPLER]=DP_CAP[VK_DESCRIPTOR_TYPE_SAMPLER];
    assert(vk_alloc_set(0)&&create_calls==1&&alloc_calls==1);
    assert(vk_alloc_set(0)&&create_calls==2&&alloc_calls==2);
    reset();needs[VK_DESCRIPTOR_TYPE_SAMPLER]=1;
    assert(vk_alloc_set(0));fail_next=1;
    assert(vk_alloc_set(0)&&create_calls==2&&alloc_calls==3);
    reset();fail_all=1;
    if(!setjmp(escaped)){vk_alloc_set(0);assert(0);}
    assert(create_calls==1&&alloc_calls==1);
    reset();fail_meta=1;
    if(!setjmp(escaped)){vk_alloc_set(0);assert(0);}
    assert(!slot.dp&&!slot.capdp&&!slot.ndp&&!create_calls);
    reset();return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(DM/'third_party/vulkan-headers/include'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
