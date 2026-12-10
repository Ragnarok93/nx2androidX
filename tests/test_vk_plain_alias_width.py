"""Different texel widths may alias identical byte rows; preserve the bytes."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PlainAliasWidth(unittest.TestCase):
    def test_cross_width_transfer(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        start = src.index('static int plain_alias_stale(')
        if 'static int plain_alias_bpb(unsigned bpb) {' in src:
            start = src.index('static int plain_alias_bpb(unsigned bpb) {')
        end = src.index('\n}',src.index('static int plain_alias_copy_locked(',start))+2
        fixture = r'''#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <string.h>
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_LAYOUT_GENERAL 1
#define VK_IMAGE_VIEW_TYPE_2D 1
#define VK_IMAGE_USAGE_TRANSFER_SRC_BIT 1
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT 2
#define VK_CONTENT_GPU 1
#define VKLOG(...) ((void)0)
#define VK_BUFFER_USAGE_TRANSFER_SRC_BIT 1
#define VK_BUFFER_USAGE_TRANSFER_DST_BIT 2
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO 2
#define VK_SHARING_MODE_EXCLUSIVE 0
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT 1
#define VK_NULL_HANDLE 0
#define VK_SUCCESS 0
#define VK_ERROR_DEVICE_LOST -4
#define VKCHK(x) assert((x)==0)
typedef int VkCommandBuffer,VkBuffer,VkDeviceMemory,VkResult;
typedef uint64_t VkDeviceSize;
#define VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER 44
#define VK_ACCESS_TRANSFER_WRITE_BIT 4096
#define VK_ACCESS_TRANSFER_READ_BIT 2048
#define VK_QUEUE_FAMILY_IGNORED UINT32_MAX
#define VK_PIPELINE_STAGE_TRANSFER_BIT 4096
typedef struct {unsigned sType;const void *pNext;unsigned srcAccessMask,dstAccessMask,srcQueueFamilyIndex,dstQueueFamilyIndex;VkBuffer buffer;VkDeviceSize offset,size;} VkBufferMemoryBarrier;
typedef struct {unsigned aspectMask,mipLevel,baseArrayLayer,layerCount;} VkImageSubresourceLayers;
typedef struct {int x,y,z;} VkOffset3D;
typedef struct {unsigned width,height,depth;} VkExtent3D;
typedef struct {VkImageSubresourceLayers srcSubresource;VkOffset3D srcOffset;VkImageSubresourceLayers dstSubresource;VkOffset3D dstOffset;VkExtent3D extent;} VkImageCopy;
typedef struct {uint64_t bufferOffset;unsigned bufferRowLength,bufferImageHeight;VkImageSubresourceLayers imageSubresource;VkOffset3D imageOffset;VkExtent3D imageExtent;} VkBufferImageCopy;
typedef struct {int sType;void *pNext;unsigned flags;uint64_t size;unsigned usage,sharingMode,queueFamilyIndexCount;void *pQueueFamilyIndices;} VkBufferCreateInfo;
typedef struct {uint64_t size,alignment;unsigned memoryTypeBits;} VkMemoryRequirements;
typedef struct {int sType;void *pNext;uint64_t allocationSize;unsigned memoryTypeIndex;} VkMemoryAllocateInfo;
typedef struct {uint64_t size,layer_size;uint32_t align,layers,bpb;unsigned tileH,tileD;} nvn_texlayout;
typedef struct vkimg {uint64_t pool;int64_t off,size;unsigned img,aspect,levels,layers,d,samples,w,h,vtype,usage,layout,flags;
    int gpu_w,packaged;void *lin_mem,*rs_backing,*bc_of,*bc_draw;
    struct vkimg *ovl[8];int novl;unsigned plain_alias_incomplete;
    nvn_texlayout plain_alias_layout;
    uint64_t wseq,content_seq,plain_alias_copy_seq,guest_clear_write,plain_alias_write,last_use;unsigned content_kind;} vkimg_t;
static struct {int dev;} V;
static unsigned copies,barriers,scoped,stage_reads,stage_writes,retired,destroyed,freed,fail;
static unsigned char data[2][2048],stage[2048];
static uint64_t bytes;
static void vk_img_barrier_all(int cb){(void)cb;barriers++;}
static void vkCmdPipelineBarrier(int cb,unsigned st,unsigned dt,unsigned flags,unsigned mn,const void *m,unsigned bn,const VkBufferMemoryBarrier *b,unsigned in,const void *im){
    assert(cb==1&&st==VK_PIPELINE_STAGE_TRANSFER_BIT&&dt==VK_PIPELINE_STAGE_TRANSFER_BIT&&!flags&&!mn&&!m&&bn==1&&!in&&!im);
    assert(b->sType==VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER&&!b->pNext&&b->srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT&&b->dstAccessMask==VK_ACCESS_TRANSFER_READ_BIT);
    assert(b->srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED&&b->dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED&&b->buffer==3&&!b->offset&&b->size==2048);
    assert(stage_reads==stage_writes+1);scoped++;
}
static void vkCmdCopyImage(int cb,unsigned a,int al,unsigned b,int bl,unsigned n,const VkImageCopy *r){(void)cb;assert(a==1&&b==2&&al==1&&bl==1&&n==1&&r->extent.width==32);memcpy(data[1],data[0],2048);copies++;}
static uint64_t mtl_last_fence(void){return 99;}
static int vkCreateBuffer(int dev,const VkBufferCreateInfo *i,void *alloc,VkBuffer *b){(void)dev;(void)alloc;bytes=i->size;assert(bytes==2048);if(fail==1)return -2;*b=3;return 0;}
static void vkGetBufferMemoryRequirements(int dev,VkBuffer b,VkMemoryRequirements *r){(void)dev;assert(b==3);*r=(VkMemoryRequirements){bytes,16,1};}
static unsigned vk_mem_type(unsigned b,unsigned want,unsigned avoid){(void)b;(void)want;(void)avoid;return fail==2?UINT32_MAX:0;}
static int vkAllocateMemory(int dev,const VkMemoryAllocateInfo *i,void *alloc,VkDeviceMemory *m){(void)dev;(void)i;(void)alloc;if(fail==3)return -2;*m=4;return 0;}
static int vkBindBufferMemory(int dev,VkBuffer b,VkDeviceMemory m,uint64_t o){(void)dev;assert(b==3&&m==4&&!o);return fail==4?-2:0;}
static void vkDestroyBuffer(int dev,VkBuffer b,void *alloc){(void)dev;(void)alloc;assert(b==3);destroyed++;}
static void vkFreeMemory(int dev,VkDeviceMemory m,void *alloc){(void)dev;(void)alloc;assert(m==4);freed++;}
static void vk_defer_free_buffer(VkBuffer b,VkDeviceMemory m){assert(b==3&&m==4);retired++;}
static void vkCmdCopyImageToBuffer(int cb,unsigned a,int al,VkBuffer b,unsigned n,const VkBufferImageCopy *r){(void)cb;assert(a==1&&al==1&&b==3&&n==1&&!r->bufferOffset&&!r->bufferRowLength&&!r->bufferImageHeight&&r->imageExtent.width==128&&r->imageExtent.height==16);memcpy(stage,data[0],2048);stage_reads++;}
static void vkCmdCopyBufferToImage(int cb,VkBuffer b,unsigned a,int al,unsigned n,const VkBufferImageCopy *r){(void)cb;assert(a==2&&al==1&&b==3&&n==1&&r->imageExtent.width==32&&r->imageExtent.height==16);memcpy(data[1],stage,2048);stage_writes++;}
'''
        cases = r'''
int main(void){
    vkimg_t a={.pool=1,.size=4096,.img=1,.aspect=1,.levels=1,.layers=1,.d=1,.samples=1,.w=128,.h=16,.vtype=1,.usage=3,.layout=1,.gpu_w=1,.novl=1,.plain_alias_layout={4096,4096,512,1,1,1,0},.wseq=5,.content_seq=3,.plain_alias_write=5,.content_kind=1};
    vkimg_t b=a;b.img=2;b.w=32;b.plain_alias_layout.bpb=4;b.wseq=b.content_seq=b.plain_alias_write=0;b.gpu_w=b.content_kind=0;
    a.ovl[0]=&b;b.ovl[0]=&a;
    for(unsigned i=0;i<2048;i++)data[0][i]=(unsigned char)(i*13+7);
    assert(plain_alias_stale(&a,&b));
    for(fail=1;fail<=4;fail++){assert(!plain_alias_copy_locked(1,&a,&b));assert(!b.content_seq&&!stage_reads&&!stage_writes&&!retired);}
    assert(destroyed==3&&freed==1);
    fail=0;assert(plain_alias_copy_locked(1,&a,&b));
    assert(!copies&&stage_reads==1&&stage_writes==1&&retired==1&&barriers==2&&scoped==1&&!memcmp(data[0],data[1],2048));
    assert(b.content_seq==3&&b.plain_alias_copy_seq==3&&a.last_use==100&&b.last_use==100);
    assert(plain_alias_copy_locked(1,&a,&b));assert(stage_reads==1);
    a.wseq=a.plain_alias_write=6;a.content_seq=4;
    b.w=31;assert(!plain_alias_stale(&a,&b));b.w=32;
    b.h=15;assert(!plain_alias_stale(&a,&b));b.h=16;
    b.plain_alias_layout.bpb=3;assert(!plain_alias_stale(&a,&b));b.plain_alias_layout.bpb=4;
    b.plain_alias_layout.tileH=2;assert(!plain_alias_stale(&a,&b));b.plain_alias_layout.tileH=1;
    a.size=b.size=1024;a.plain_alias_layout.size=b.plain_alias_layout.size=1024;assert(!plain_alias_stale(&a,&b));
    a.size=b.size=4096;a.plain_alias_layout.size=b.plain_alias_layout.size=4096;
    a.w=32;a.plain_alias_layout.bpb=4;plain_alias_copy_locked(1,&a,&b);assert(copies==1&&stage_reads==1&&b.content_seq==4);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable','-Wno-missing-field-initializers','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
