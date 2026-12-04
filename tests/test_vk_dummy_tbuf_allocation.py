"""Failed dummy texel-buffer initialization never publishes partial Vulkan objects."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class DummyTexelAllocation(unittest.TestCase):
    def test_production_allocator(self):
        s=(A/'gfx_vk_tex.c').read_text()
        body=s[s.index('VkBufferView vk_dummy_tbuf('):s.index('// Uniform and storage texel views share pools.')]
        code=r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "gfx_vk_format_properties.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <assert.h>
#define VKLOG(...) ((void)0)
static struct {VkDevice dev;VkPhysicalDevice pd;} V;
VkBufferView vk_dummy_tbuf_typed(int storage,int numeric);
static VkFormat last_format;
static int unsupported;
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p,VkFormat f,VkFormatProperties *out){(void)p;(void)f;*out=(VkFormatProperties){.bufferFeatures=unsupported?0:VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT|VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT};}
static unsigned fail,creates,destroys,allocs,frees,binds,maps,unmaps,views;
static unsigned char bytes[65536];
static VkResult vkCreateBuffer(VkDevice d,const VkBufferCreateInfo *c,const VkAllocationCallbacks *a,VkBuffer *b){
    (void)d;assert(c->size==65536&&!a);++creates;if(fail==1)return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *b=(VkBuffer)(uintptr_t)1;return VK_SUCCESS;
}
static void vkGetBufferMemoryRequirements(VkDevice d,VkBuffer b,VkMemoryRequirements *r){
    (void)d;assert(b);*r=(VkMemoryRequirements){65536,256,1};
}
static uint32_t vk_mem_type(uint32_t b,VkMemoryPropertyFlags w,VkMemoryPropertyFlags a){
    assert(b==1&&w&&a==0);return fail==2?UINT32_MAX:0;
}
static VkResult vkAllocateMemory(VkDevice d,const VkMemoryAllocateInfo *i,const VkAllocationCallbacks *a,VkDeviceMemory *m){
    (void)d;assert(i->memoryTypeIndex==0&&!a);++allocs;if(fail==3)return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *m=(VkDeviceMemory)(uintptr_t)2;return VK_SUCCESS;
}
static VkResult vkBindBufferMemory(VkDevice d,VkBuffer b,VkDeviceMemory m,VkDeviceSize o){
    (void)d;assert(b&&m&&!o);++binds;return fail==4?VK_ERROR_OUT_OF_DEVICE_MEMORY:VK_SUCCESS;
}
static VkResult vkMapMemory(VkDevice d,VkDeviceMemory m,VkDeviceSize o,VkDeviceSize n,VkMemoryMapFlags f,void **p){
    (void)d;assert(m&&!o&&n==VK_WHOLE_SIZE&&!f);++maps;if(fail==5)return VK_ERROR_MEMORY_MAP_FAILED;
    *p=bytes;return VK_SUCCESS;
}
static void vkUnmapMemory(VkDevice d,VkDeviceMemory m){(void)d;assert(m);++unmaps;}
static void vkDestroyBuffer(VkDevice d,VkBuffer b,const VkAllocationCallbacks *a){(void)d;assert(b&&!a);++destroys;}
static void vkFreeMemory(VkDevice d,VkDeviceMemory m,const VkAllocationCallbacks *a){(void)d;assert(m&&!a&&destroys>=frees+1);++frees;}
static VkResult vkCreateBufferView(VkDevice d,const VkBufferViewCreateInfo *c,const VkAllocationCallbacks *a,VkBufferView *v){
    (void)d;assert(c->buffer&&!a);last_format=c->format;++views;if(fail==6)return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *v=(VkBufferView)(uintptr_t)(3+views);return VK_SUCCESS;
}
'''+body+r'''
int main(void){
    for(fail=1;fail<=5;fail++){assert(!vk_dummy_tbuf(0));assert(!views);}
    assert(creates==5&&destroys==4&&allocs==3&&frees==2&&unmaps==0);
    fail=6;memset(bytes,0xa5,sizeof bytes);
    assert(!vk_dummy_tbuf(0)&&creates==6&&allocs==4&&unmaps==1&&views==1);
    for(unsigned i=0;i<sizeof bytes;i++)assert(!bytes[i]);
    fail=0;VkBufferView v=vk_dummy_tbuf(0);
    assert(v&&creates==6&&views==2&&vk_dummy_tbuf(0)==v&&views==2);
    assert(vk_dummy_tbuf(1)&&views==3&&creates==6);
    assert(destroys==4&&frees==2);
    unsupported=1;assert(!vk_dummy_tbuf_typed(0,0)&&views==3);
    unsupported=0;V.pd=(VkPhysicalDevice)(uintptr_t)1;VkBufferView fv=vk_dummy_tbuf_typed(0,0);
    assert(fv&&fv!=v&&last_format==VK_FORMAT_R32_SFLOAT&&views==4);
    assert(vk_dummy_tbuf_typed(0,0)==fv&&views==4);
    assert(vk_dummy_tbuf_typed(1,2)&&last_format==VK_FORMAT_R32_SINT&&views==5);
    assert(vk_dummy_tbuf_typed(1,0)&&last_format==VK_FORMAT_R32_SFLOAT&&views==6);
    assert(!vk_dummy_tbuf_typed(0,3)&&views==6&&creates==6);
    assert(vk_dummy_storage_tbuf(3)==vk_dummy_tbuf_typed(1,0));
    assert(vk_dummy_storage_tbuf(24)==vk_dummy_tbuf_typed(1,2));
    assert(vk_dummy_storage_tbuf(33)==vk_dummy_tbuf(1));
    assert(vk_dummy_storage_tbuf(0)==vk_dummy_tbuf(1)&&views==6);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-missing-field-initializers','-pthread','-I',str(A),'-I',str(A.parent/'third_party/vulkan-headers/include'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_all_descriptor_paths_check_missing_views(self):
        e=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('if (!bv[nbv + k]) {g_rs_collect=NULL;return VK_NULL_HANDLE;}',e)
        self.assertGreaterEqual(e.count('if (!bv[nbv]) {g_rs_collect=NULL;return VK_NULL_HANDLE;}'),2)

    def test_known_declarations_choose_typed_fallback(self):
        e=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('vk_dummy_tbuf_typed(0,0)',e)
        self.assertIn('vk_dummy_storage_tbuf(b->fmt)',e)
        t=(A/'gfx_vk_tex.c').read_text()
        self.assertIn('case 3: return vk_dummy_tbuf_typed(1,0);',t)
        self.assertIn('case 24: return vk_dummy_tbuf_typed(1,2);',t)
        self.assertIn('case 33: return vk_dummy_tbuf_typed(1,1);',t)
