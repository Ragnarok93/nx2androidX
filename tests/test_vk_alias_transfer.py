"""Only valid, complete native color transfers may establish new alias authority."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AliasTransfer(unittest.TestCase):
    def test_region_and_buffer_proof(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a = src.index('static int plain_alias_region_kind(')
        b = src.index('\n}',src.index('static void plain_alias_certify_transfer(',a))+2
        fixture = r'''#include <stdint.h>
#include <assert.h>
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_LAYOUT_GENERAL 1
typedef unsigned VkBuffer;
typedef uint64_t VkDeviceSize;
typedef struct {unsigned aspectMask,mipLevel,baseArrayLayer,layerCount;} VkImageSubresourceLayers;
typedef struct {int x,y,z;} VkOffset3D;
typedef struct {unsigned width,height,depth;} VkExtent3D;
typedef struct {uint64_t bufferOffset;unsigned bufferRowLength,bufferImageHeight;VkImageSubresourceLayers imageSubresource;VkOffset3D imageOffset;VkExtent3D imageExtent;} VkBufferImageCopy;
typedef struct {uint64_t pool;int64_t off,size;unsigned aspect,levels,layers,d,samples,w,h,layout,packaged;void *lin_mem,*rs_backing,*bc_of,*bc_draw;struct {unsigned bpb;} plain_alias_layout;uint64_t wseq,plain_alias_write;int novl,nvn_format;} vkimg_t;
typedef struct {int is_int,compressed,dec;} vkfmt_t;
static const vkfmt_t fmts[]={{0,0,0},{1,0,0},{1,1,0},{1,0,1}};
static const vkfmt_t *vk_fmt(int n){return n>=0&&n<4?&fmts[n]:0;}
static uint64_t g_guest_clear_revision=1,capacity=4096,requested;
static int vk_buf_at(uint64_t a,uint64_t n,VkBuffer *b,VkDeviceSize *off){requested=n;if(a!=100 || n>capacity)return 0;*b=3;*off=16;return 1;}
'''
        cases = r'''
int main(void){
    vkimg_t im={.pool=1,.size=4096,.aspect=1,.levels=1,.layers=1,.d=1,.samples=1,.w=32,.h=16,.layout=1,.plain_alias_layout={4},.wseq=5};
    VkImageSubresourceLayers l={1,0,0,1};VkOffset3D o={0,0,0};VkExtent3D e={32,16,1};
    assert(plain_alias_region_kind(&im,l,o,e)==2);
    e.width=16;assert(plain_alias_region_kind(&im,l,o,e)==1);
    o.x=17;assert(!plain_alias_region_kind(&im,l,o,e));o.x=16;assert(plain_alias_region_kind(&im,l,o,e)==1);
    o.x=-1;assert(!plain_alias_region_kind(&im,l,o,e));o.x=0;
    l.mipLevel=1;assert(!plain_alias_region_kind(&im,l,o,e));l.mipLevel=0;
    im.packaged=1;assert(!plain_alias_region_kind(&im,l,o,e));im.packaged=0;
    e.width=32;VkBufferImageCopy r={16,40,0,l,o,e};
    assert(plain_alias_buffer_source(&im,&r,100,3));assert(requested==(15*40+32)*4);
    capacity=requested-1;assert(!plain_alias_buffer_source(&im,&r,100,3));capacity=4096;
    r.bufferRowLength=31;assert(!plain_alias_buffer_source(&im,&r,100,3));r.bufferRowLength=40;
    r.bufferOffset=18;assert(!plain_alias_buffer_source(&im,&r,100,3));r.bufferOffset=16;
    assert(!plain_alias_buffer_source(&im,&r,100,4));
    plain_alias_certify_transfer(&im,0);assert(!im.plain_alias_write&&g_guest_clear_revision==1);
    plain_alias_certify_transfer(&im,1);assert(im.plain_alias_write==5&&g_guest_clear_revision==2);
    for(int fmt=-1;fmt<4;fmt++)for(int ovl=0;ovl<=8;ovl++)for(int complete=0;complete<2;complete++) {
        im.nvn_format=fmt;im.novl=ovl;im.plain_alias_write=0;g_guest_clear_revision=1;
        plain_alias_certify_transfer(&im,complete);
        assert(g_guest_clear_revision==1u+(unsigned)(complete||(ovl&&fmt==1)));
        assert(im.plain_alias_write==(complete?5u:0u));
    }
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[a:b]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
