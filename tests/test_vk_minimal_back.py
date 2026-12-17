"""Replay the terrain transfer through the production Tegra layout functions."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / 'nxnative/dm'


class MinimalBack(unittest.TestCase):
    def test_relocation_and_reuse(self):
        with tempfile.TemporaryDirectory() as d:
            exe=Path(d)/'tile'
            subprocess.run(['cc','-std=c11','-Werror','-Wall','-Wextra','-pthread',
                            '-fsanitize=undefined','-fno-sanitize-recover=all',
                            '-I',DM/'android','-I',DM/'third_party/vulkan-headers/include',
                            DM/'gfx/nvn/nvn_tex.c',DM/'gfx/tex/nvn_deswizzle.c',
                            '-x','c','-','-o',exe],check=True,text=True,input=r"""
#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <pthread.h>
#include <assert.h>
#include <string.h>
#include "../gfx/tex/nvn_deswizzle.h"
enum { NVN_TEXTURE_TARGET_2D=1, NVN_FORMAT_RG8=13, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT=512,
       NVN_TEXTURE_FLAGS_LINEAR=16, NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET=64, NVN_TEXTURE_FLAGS_SPARSE=32, NSLOT=2 };
typedef struct {nvn_texdesc d;void *pool;uint8_t *mem;int has_layout;nvn_texlayout L;} tex_t;
typedef struct {VkFormat fmt;unsigned w,h,d,levels,layers,samples,usage; VkImage img;} vkimg_t;
typedef struct {unsigned flags,zero_copy,noncoherent,has_inner,serial;} vkpool_t;
static vkpool_t pool={0x24,1,0,0,1};
static pthread_rwlock_t g_pool_mu=PTHREAD_RWLOCK_INITIALIZER;
static int g_cur, fail, value=1, prepared;
static uint8_t mem[524288],staging[2097152],result[135200],before[524288];
static unsigned cursor;
static vkpool_t *pool_lookup_locked(uint64_t a,uint64_t n,int *k){
    (void)k;assert(a==(uintptr_t)mem && n<=sizeof mem);return &pool;
}
static void *vk_scratch_try(uint64_t n,int align,VkBuffer *buf,VkDeviceSize *off){
    assert(align==16);if(fail)return NULL;
    *buf=(VkBuffer)1; *off=cursor;cursor+=(n+15)&~15ull;
    assert(cursor<=sizeof staging);return staging+*off;
}
#define vk_cmd() ((VkCommandBuffer)1)
#define vk_img_barrier_all(cb) assert(cb)
#define vkCmdPipelineBarrier(cb,a,b,c,n,h,...) assert((h)->dstAccessMask==VK_ACCESS_HOST_READ_BIT)
#define VKRED_ONCE(...) assert(0)
#define vk_gpu_wrote(addr,len) assert((addr) && (len))
#define dm_guest_write_prepare(p,n) do{assert((p)>=mem && (p)+(n)<=mem+sizeof mem);prepared++;}while(0)
static void vkCmdCopyImageToBuffer(VkCommandBuffer cb,VkImage img,VkImageLayout layout,VkBuffer buf,
                                  unsigned n,const VkBufferImageCopy *r){
    assert(cb && img && buf && layout==VK_IMAGE_LAYOUT_GENERAL && n==1);
    unsigned side=260u>>r->imageSubresource.mipLevel;
    assert(r->imageExtent.width==side && r->imageExtent.height==side);
    memset(staging+r->bufferOffset,value++,side*side*2);
}
#include "gfx_vk_minimal_back.inc"
int main(void){
    tex_t t={.pool=&pool,.mem=mem,.d={.target=1,.format=13,.width=260,.height=260,
                                      .depth=1,.levels=9,.flags=512}};
    nvn_tex_layout(&t.d,&t.L);
    vkimg_t im={VK_FORMAT_R8G8_UNORM,260,260,1,9,1,1,VK_IMAGE_USAGE_TRANSFER_SRC_BIT,(VkImage)1};
    memset(mem,57,sizeof mem);
    fail=1;vk_minimal_store(&im,&t,0);fail=0;
    pool.flags=0x21;vk_minimal_store(&im,&t,0);pool.flags=0x24;
    t.d.flags=0;vk_minimal_store(&im,&t,0);t.d.flags=512;
    vk_minimal_store(&im,&t,9);assert(!tile_slots[0].count);
    for(int lv=0;lv<9;lv++) vk_minimal_store(&im,&t,lv);
    vk_minimal_store(&im,&t,0);assert(!prepared);tile_complete(0);assert(prepared==9);
    memcpy(before,mem,sizeof mem);
    for(int lv=0;lv<9;lv++){
        int side=260>>lv;
        assert(!nvn_deswizzle(&t.d,lv,0,before,result,side*2));
        for(int j=0;j<side*side*2;j++)assert(result[j]==(lv?lv+1:10));
    }
    g_cur=1;vk_minimal_store(&im,&t,1);vk_minimal_store(&im,&t,3);
    mem[nvn_tex_level_offset(&t.d,1)]++;
    memcpy(before,mem,sizeof mem);
    tile_complete(1);assert(prepared==10);
    uint64_t off,len;assert(nvn_tex_level_slice(&t.d,&t.L,3,0,&off,&len));
    assert(!memcmp(mem,before,off) && !memcmp(mem+off+len,before+off+len,sizeof mem-off-len));
    tile_slots[1].count=0;vk_minimal_store(&im,&t,0);pool.serial++;
    tile_complete(1);assert(prepared==10);
}
""")
            subprocess.run([exe],check=True)
