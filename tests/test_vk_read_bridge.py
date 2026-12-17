"""Replay physical chunks and sparse page remaps through the production bridge."""
from pathlib import Path
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class StorageBridge(unittest.TestCase):
    def test_gather(self):
        source = (DM / 'gfx/nvn/hle_nvn.c').read_text()
        begin = source.index('int nvn_sparse_buffer_runs(')
        runs = source[begin:source.index('\n}', begin)+2]
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'bridge'
            subprocess.run(['cc', '-std=c11', '-Werror', '-Wall', '-Wextra', '-pthread',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            '-I', DM/'android', '-I', DM/'third_party/vulkan-headers/include',
                            '-x', 'c', '-', '-o', exe], input=HARNESS.replace('/*runs*/', runs),
                           text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)


HARNESS = r"""
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
#include <string.h>

typedef struct { const uint8_t *phys; } vpte;
struct vpool { uint8_t *base; uint64_t size,len; };
static struct vpool vp={(uint8_t*)0x100000,16384,16384},*g_vp[]={&vp};
static int g_nvp=1;
static pthread_mutex_t g_vp_mu=PTHREAD_MUTEX_INITIALIZER;
static vpte pages[4];
static const vpte *vpt_get(const struct vpool *v,uint64_t at){
    assert(at<v->size);
    return &pages[at>>12];
}
/*runs*/
typedef struct { uint64_t lo,hi,base,end,boff; VkBuffer buf; int has_inner; } vkpool_t;
static vkpool_t p[]={{4096,8192,4096,12288,0,(VkBuffer)1,0},
                     {8192,12288,4096,12288,0,(VkBuffer)2,0}};
static struct { VkDevice dev; VkPhysicalDeviceProperties props; } V;
static _Atomic uint64_t g_pool_retiring_bytes;
static int active=1,blocked,copies,retired,allocated,created,destroyed,freed,failure,barriers;
static uint32_t gen=1;
static uint8_t data[2][4096],result[8192];
static vkpool_t *vk_pool_of(uint64_t a,uint64_t n){
    assert(n==1);
    return a>=4096 && a<12288 ? &p[(a>>12)-1] : NULL;
}
static int vk_tile_cpu_readable(uint64_t a,uint64_t n){return n && !(blocked && a>=8192);}
static int vk_sub_open(void){return active;}
static uint32_t vk_pool_gen(void){return gen;}
static uint32_t vk_mem_type(uint32_t bits,uint32_t want,uint32_t avoid){
    assert(bits==1 && want==VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT && !avoid);
    return 0;
}
static VkCommandBuffer vk_upload_cmd(void){return (VkCommandBuffer)1;}
static void vk_img_barrier_all(VkCommandBuffer cb){assert(cb); barriers++;}
static void pool_defer_free_buffer(VkBuffer b,VkDeviceMemory mem,uint64_t n){
    assert(b && mem && n==8192 && barriers==retired+1);
    retired++;
}
static VkResult vkCreateBuffer(VkDevice d,const VkBufferCreateInfo *info,void *alloc,VkBuffer *buf){
    assert(!d && !alloc && info->size<=8192 && (info->usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT));
    *buf=(VkBuffer)(uintptr_t)(3+created++);
    return VK_SUCCESS;
}
static void vkGetBufferMemoryRequirements(VkDevice d,VkBuffer b,VkMemoryRequirements *req){
    assert(!d && b);
    *req=(VkMemoryRequirements){8192,256,1};
}
static VkResult vkAllocateMemory(VkDevice d,const VkMemoryAllocateInfo *ai,void *alloc,VkDeviceMemory *m){
    assert(!d && !alloc && ai->allocationSize==8192);
    if (failure==1) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    allocated++; *m=(VkDeviceMemory)1;
    return VK_SUCCESS;
}
static VkResult vkBindBufferMemory(VkDevice d,VkBuffer b,VkDeviceMemory mem,VkDeviceSize off){
    assert(!d && b && mem && !off);
    return failure==2 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
static void vkFreeMemory(VkDevice d,VkDeviceMemory m,void *a){assert(!d && m && !a);freed++;}
static void vkDestroyBuffer(VkDevice d,VkBuffer b,void *a){assert(!d && b && !a);destroyed++;}
static void vkCmdCopyBuffer(VkCommandBuffer cb,VkBuffer src,VkBuffer dst,uint32_t count,const VkBufferCopy *c){
    assert(cb && dst && count==1 && c->srcOffset+c->size<=4096 && c->dstOffset+c->size<=8192);
    assert((uintptr_t)src==1 || (uintptr_t)src==2);
    memcpy(result+c->dstOffset,data[(uintptr_t)src-1]+c->srcOffset,c->size);
    copies++;
}
#include "gfx_vk_read_bridge.inc"
int main(void){
    V.props.limits.maxStorageBufferRange=128u<<20;
    V.props.limits.minStorageBufferOffsetAlignment=256;
    memset(data[0],11,4096);memset(data[1],22,4096);
    const uint64_t a=(uintptr_t)vp.base;
    uint64_t src[2],len[2];
    pages[0].phys=(uint8_t*)4096;pages[1].phys=(uint8_t*)8192;
    assert(nvn_sparse_buffer_runs(a+37,6000,src,len,1)==1 && src[0]==4133 && len[0]==6000);
    assert(!nvn_sparse_buffer_runs(a+2000,7000,src,len,2));
    assert(!nvn_sparse_buffer_runs(UINT64_MAX-4,8,src,len,2));
    assert(!nvn_sparse_buffer_runs(a+16380,8,src,len,2));
    VkDescriptorBufferInfo out={0};
    assert(vk_bridge_storage(a+256,512,1,1,&out));
    assert(out.buffer==p[0].buf && out.offset==256 && out.range==512);
    active=0;
    assert(!vk_bridge_storage(7936,512,0,1,&out));
    active=1;
    blocked=1;
    assert(!vk_bridge_storage(7936,512,0,1,&out));
    blocked=0;
    p[1].has_inner=1;
    assert(!vk_bridge_storage(7936,512,0,1,&out));
    p[1].has_inner=0;
    p[1].base=8192;
    assert(!vk_bridge_storage(7936,512,0,1,&out));
    p[1].base=4096;
    assert(!vk_bridge_storage(7936,511,0,1,&out));
    assert(!vk_bridge_storage(a,8196,1,1,&out));
    assert(!vk_bridge_storage(a,BRIDGE_LIMIT+1,1,1,&out));
    assert(!created && !copies && !barriers);
    assert(vk_bridge_storage(7936,512,0,1,&out));
    assert(copies==2 && retired==1 && !out.offset && out.range==512);
    assert(result[255]==11 && result[256]==22);
    assert(vk_bridge_storage(7936,512,0,1,&out) && copies==2);
    blocked=1;
    assert(!vk_bridge_storage(7936,512,0,1,&out));
    blocked=0;
    assert(vk_bridge_storage(7936,512,0,2,&out) && copies==4);
    gen++;
    assert(vk_bridge_storage(7936,512,0,2,&out) && copies==6);
    assert(vk_bridge_storage(a,8192,1,2,&out) && copies==8);
    assert(result[0]==11 && result[8191]==22);
    pages[0].phys=(uint8_t*)8192;pages[1].phys=(uint8_t*)4096;
    assert(!nvn_sparse_buffer_runs(a,8192,src,len,1));
    assert(vk_bridge_storage(a,8192,1,2,&out) && copies==10);
    assert(result[0]==22 && result[8191]==11);
    g_pool_retiring_bytes=BRIDGE_BUDGET;
    assert(!vk_bridge_storage(a,8192,1,3,&out));
    g_pool_retiring_bytes=0;
    failure=1;
    assert(!vk_bridge_storage(a,8192,1,3,&out));
    failure=2;
    assert(!vk_bridge_storage(a,8192,1,3,&out));
    assert(destroyed==3 && freed==1 && retired==5 && copies==10);
    assert(allocated==retired+freed && created==retired+destroyed);
}
"""
