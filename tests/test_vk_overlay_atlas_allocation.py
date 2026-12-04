"""Atlas allocation is all-or-nothing for procedural and theme overlays."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class OverlayAtlasAllocation(unittest.TestCase):
    def test_production_allocator_failure_and_cleanup(self):
        s=(A/'gfx_vk_present.c').read_text()
        start=s.index('typedef struct {\n    VkImage img; VkDeviceMemory mem; VkImageView view;')
        body=s[start:s.index('static void ov_theme_upload(',start)]
        code=r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <stdint.h>
#include <assert.h>
static struct {VkDevice dev;} V;
static unsigned step,fail,live,unmaps;
static unsigned char px[64];
static int next(void){return ++step!=fail;}
#define HANDLE(T,n) ((T)(uintptr_t)(n))
static VkResult vkCreateImage(VkDevice d,const VkImageCreateInfo *c,const VkAllocationCallbacks *a,VkImage *v){
    (void)d;(void)a;assert(c->extent.width==4&&c->extent.height==4);
    if(!next())return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *v=HANDLE(VkImage,1);live|=1;return VK_SUCCESS;
}
static void vkGetImageMemoryRequirements(VkDevice d,VkImage i,VkMemoryRequirements *r){
    (void)d;assert(i&&live&1);*r=(VkMemoryRequirements){64,4,1};
}
static uint32_t vk_mem_type(uint32_t b,VkMemoryPropertyFlags w,VkMemoryPropertyFlags a){
    assert(b==1&&w&&!a);return next()?0:UINT32_MAX;
}
static VkResult vkAllocateMemory(VkDevice d,const VkMemoryAllocateInfo *i,const VkAllocationCallbacks *a,VkDeviceMemory *v){
    (void)d;(void)a;assert(i->allocationSize==64&&i->memoryTypeIndex==0);
    if(!next())return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    unsigned bit=live&2?16:2;*v=HANDLE(VkDeviceMemory,bit);live|=bit;return VK_SUCCESS;
}
static VkResult vkBindImageMemory(VkDevice d,VkImage i,VkDeviceMemory m,VkDeviceSize o){
    (void)d;assert(i&&m&&!o);return next()?VK_SUCCESS:VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static VkResult vkCreateImageView(VkDevice d,const VkImageViewCreateInfo *i,const VkAllocationCallbacks *a,VkImageView *v){
    (void)d;(void)a;assert(i->image);if(!next())return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *v=HANDLE(VkImageView,4);live|=4;return VK_SUCCESS;
}
static VkResult vkCreateBuffer(VkDevice d,const VkBufferCreateInfo *i,const VkAllocationCallbacks *a,VkBuffer *v){
    (void)d;(void)a;assert(i->size==64);if(!next())return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *v=HANDLE(VkBuffer,8);live|=8;return VK_SUCCESS;
}
static void vkGetBufferMemoryRequirements(VkDevice d,VkBuffer b,VkMemoryRequirements *r){
    (void)d;assert(b&&live&8);*r=(VkMemoryRequirements){64,4,1};
}
static VkResult vkBindBufferMemory(VkDevice d,VkBuffer b,VkDeviceMemory m,VkDeviceSize o){
    (void)d;assert(b&&m&&!o);return next()?VK_SUCCESS:VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static VkResult vkMapMemory(VkDevice d,VkDeviceMemory m,VkDeviceSize o,VkDeviceSize n,VkMemoryMapFlags f,void **p){
    (void)d;assert(m&&!o&&n==VK_WHOLE_SIZE&&!f);if(!next())return VK_ERROR_MEMORY_MAP_FAILED;
    *p=px;live|=32;return VK_SUCCESS;
}
static void vkUnmapMemory(VkDevice d,VkDeviceMemory m){(void)d;assert(m&&(live&32));live&=~32u;++unmaps;}
static void vkDestroyBuffer(VkDevice d,VkBuffer b,const VkAllocationCallbacks *a){(void)d;(void)a;assert(b&&(live&8)&&!(live&32));live&=~8u;}
static void vkDestroyImageView(VkDevice d,VkImageView v,const VkAllocationCallbacks *a){(void)d;(void)a;assert(v&&(live&4));live&=~4u;}
static void vkDestroyImage(VkDevice d,VkImage i,const VkAllocationCallbacks *a){(void)d;(void)a;assert(i&&(live&1)&&!(live&4));live&=~1u;}
static void vkFreeMemory(VkDevice d,VkDeviceMemory m,const VkAllocationCallbacks *a){
    (void)d;(void)a;unsigned bit=(unsigned)(uintptr_t)m;assert(live&bit);
    assert(bit==2?!(live&1):!(live&(8|32)));live&=~bit;
}
'''+body+r'''
int main(void){
    ov_atlas_resources a={0};
    assert(!ov_atlas_make(0,4,&a)&&!step);
    for(fail=1;fail<=10;fail++){
        step=0;assert(!ov_atlas_make(4,4,&a)&&step==fail&&!live);
        assert(!a.img&&!a.mem&&!a.view&&!a.up&&!a.upm&&!a.px);
    }
    fail=step=0;assert(ov_atlas_make(4,4,&a)&&live==63&&a.px==px);
    ov_atlas_drop(&a);assert(!live&&unmaps==1&&!a.px&&!a.img);
    ov_atlas_drop(&a);assert(!live&&unmaps==1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-missing-field-initializers','-I',str(A.parent/'third_party/vulkan-headers/include'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_both_paths_use_allocator(self):
        s=(A/'gfx_vk_present.c').read_text()
        theme=s[s.index('static void ov_theme_upload('):s.index('static int overlay_ready(')]
        self.assertIn('ov_atlas_drop(&a);',theme)
        self.assertNotIn('VKCHK(',theme)
        self.assertIn('if(!ov_atlas_make(w,th,&a))',s)
        self.assertIn('if (!g_ov.view ||',s)
