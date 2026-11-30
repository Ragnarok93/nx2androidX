"""Single-set layout lookup must reuse permanent handles without global locks."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class SingleSetLayoutMemo(unittest.TestCase):
    def test_repeated_single_set_lookup_and_normalization(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_shader.c").read_text()
        a=source.index("VkPipelineLayout vk_pipeline_layout(VkDescriptorSetLayout sets[5], int nsets) {")
        function=source[a:source.index("\n}",a)+2]
        code=r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <pthread.h>
#include <stdatomic.h>
#include "nvn_hmap.h"
typedef void *VkDescriptorSetLayout,*VkPipelineLayout;
#define VK_NULL_HANDLE NULL
enum{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO=1,VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO=2};
typedef struct{int sType;} VkDescriptorSetLayoutCreateInfo;
typedef struct{int sType;void *pNext;unsigned flags,setLayoutCount;VkDescriptorSetLayout *pSetLayouts;} VkPipelineLayoutCreateInfo;
static struct{int dev;} V;
static atomic_uint locks,creates;
static unsigned next=100000;
static int vkCreateDescriptorSetLayout(int dev,const VkDescriptorSetLayoutCreateInfo *ci,void *a,VkDescriptorSetLayout *out){(void)dev;(void)ci;(void)a;*out=(void*)1;return 0;}
static int vkCreatePipelineLayout(int dev,const VkPipelineLayoutCreateInfo *ci,void *a,VkPipelineLayout *out){(void)dev;(void)a;for(unsigned i=0;i<ci->setLayoutCount;i++)assert(ci->pSetLayouts[i]);++creates;*out=(void*)(uintptr_t)++next;return 0;}
#define VKCHK(x) assert(!(x))
static int counted_lock(pthread_mutex_t *m){++locks;return pthread_mutex_lock(m);}
#define pthread_mutex_lock counted_lock
'''+function+r'''
#undef pthread_mutex_lock
static VkPipelineLayout lookup(uintptr_t x){VkDescriptorSetLayout s[5]={(void*)x,(void*)42};VkPipelineLayout p=vk_pipeline_layout(s,1);assert(s[0] == (void*)x && s[1]==(void*)42);return p;}
static VkPipelineLayout expected;
static void *worker(void *unused){(void)unused;assert(lookup(0x1000)==expected);for(int i=0;i<100;i++)assert(lookup(0x1000)==expected);return NULL;}
int main(void){
 expected=lookup(0x1000);unsigned start=locks;
 for(int i=0;i<10000;i++)assert(lookup(0x1000)==expected);
 unsigned repeat=locks-start;printf("repeated layout requests=10000, global lock acquisitions=%u\n",repeat);fflush(stdout);if(repeat)return 6;
 VkPipelineLayout other=lookup(0x2000);assert(other!=expected);
 VkDescriptorSetLayout empty[5]={NULL,(void*)42};VkPipelineLayout ep=vk_pipeline_layout(empty,1);assert(empty[0]==(void*)1&&empty[1]==(void*)42&&ep!=expected);
 VkDescriptorSetLayout multi[5]={(void*)0x1000,NULL,(void*)77};VkPipelineLayout mp=vk_pipeline_layout(multi,2);assert(multi[1]==(void*)1&&multi[2]==(void*)77&&mp!=expected);
 VkDescriptorSetLayout multi2[5]={(void*)0x1000,NULL};assert(vk_pipeline_layout(multi2,2)==mp);
 VkPipelineLayout original[256];for(unsigned i=0;i<256;i++)original[i]=lookup(0x10000+i*16);for(unsigned i=0;i<256;i++)assert(original[i]==lookup(0x10000+i*16));
 pthread_t t[4];for(int i=0;i<4;i++)assert(!pthread_create(&t[i],NULL,worker,NULL));for(int i=0;i<4;i++)assert(!pthread_join(t[i],NULL));assert(creates==260);
 puts("single-set memo, empty and multi-set normalization, collision and cross-thread identity PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c=Path(tmp)/"case.c";c.write_text(code);exe=c.with_suffix("")
            subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror","-pthread",
                            "-I",str(ROOT/"nxnative/dm/gfx/nvn"),str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
