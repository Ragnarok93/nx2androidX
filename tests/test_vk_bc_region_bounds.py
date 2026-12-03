"""Check exact BC stand-in transfer bounds and preservation of untouched blocks."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class BcRegionBounds(unittest.TestCase):
    def test_region_validation_and_block_roundtrip(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = source.index('static int bc_region(')
        production = source[start:source.index('\n}', start) + 2]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkDeviceSize;
typedef struct {uint32_t aspectMask,mipLevel,baseArrayLayer,layerCount;} Layers;
typedef struct {int32_t x,y,z;} Offset;
typedef struct {uint32_t width,height,depth;} Extent;
typedef struct {uint64_t bufferOffset;uint32_t bufferRowLength,bufferImageHeight;Layers imageSubresource;Offset imageOffset;Extent imageExtent;} VkBufferImageCopy;
enum {VK_IMAGE_VIEW_TYPE_2D=1,VK_IMAGE_VIEW_TYPE_3D=2,VK_IMAGE_ASPECT_COLOR_BIT=1};
typedef struct {unsigned bpb,bw,bh,compressed,dec;} vkfmt_t;
static const vkfmt_t formats[]={{8,4,4,1,0},{8,1,1,0,0},{16,1,1,0,0},{8,4,4,1,1}};
static const vkfmt_t *vk_fmt(int f){return f>=0&&f<4?formats+f:NULL;}
typedef struct vkimg {struct vkimg *bc_of;uint32_t w,h,d,layers,levels;int vtype,nvn_format;} vkimg_t;
''' + production + r'''
static uint8_t original[32768], carrier[32768], scratch[32768], expected[32768];
/* Model tightly packed image/buffer transfers using the emitted regions.
 * This checks block bytes and untouched slices, not Vulkan driver execution. */
static void roundtrip(vkimg_t *d,unsigned lv,unsigned ly,unsigned n){
    VkBufferImageCopy rd,rp;VkDeviceSize bytes;
    assert(bc_region(d,lv,ly,n,&rd,&rp,&bytes));
    unsigned w=(rp.imageExtent.width+3)/4,h=(rp.imageExtent.height+3)/4;
    unsigned slice=w*h*8,first=rp.imageExtent.depth>1||d->vtype==VK_IMAGE_VIEW_TYPE_3D?(unsigned)rp.imageOffset.z:rp.imageSubresource.baseArrayLayer;
    assert(rd.imageExtent.width==w&&rd.imageExtent.height==h&&bytes==(uint64_t)slice*n);
    assert((first+n)*slice<=sizeof original);
    for(unsigned i=0;i<sizeof original;i++)original[i]=(uint8_t)(i*19+lv*7);
    memset(carrier,0,sizeof carrier);memcpy(expected,original,sizeof original);
    memcpy(scratch,original+first*slice,bytes);memcpy(carrier+first*slice,scratch,bytes);
    /* Replace one block, leaving every other block/slice unchanged. */
    memset(carrier+first*slice+slice-8,0xA7,8);memset(expected+first*slice+slice-8,0xA7,8);
    memcpy(scratch,carrier+first*slice,bytes);memcpy(original+first*slice,scratch,bytes);
    assert(!memcmp(original,expected,sizeof original));
}
int main(void){
    vkimg_t p={NULL,262,40,1,1,1,VK_IMAGE_VIEW_TYPE_2D,0};
    vkimg_t d={&p,66,10,1,1,1,VK_IMAGE_VIEW_TYPE_2D,1};
    VkBufferImageCopy rd,rp;VkDeviceSize bytes;
    roundtrip(&d,0,0,1);assert(bc_region(&d,0,0,1,&rd,&rp,&bytes)&&bytes==5280);
    assert(!bc_region(&d,1,0,1,&rd,&rp,&bytes));
    assert(!bc_region(&d,0,1,1,&rd,&rp,&bytes));
    assert(!bc_region(&d,0,0,2,&rd,&rp,&bytes));
    d.w=65;assert(!bc_region(&d,0,0,1,&rd,&rp,&bytes));d.w=66;
    d.nvn_format=2;assert(!bc_region(&d,0,0,1,&rd,&rp,&bytes));d.nvn_format=1;
    p.nvn_format=3;assert(!bc_region(&d,0,0,1,&rd,&rp,&bytes));p.nvn_format=0;
    p=(vkimg_t){NULL,32,32,32,1,6,VK_IMAGE_VIEW_TYPE_3D,0};
    d=(vkimg_t){&p,8,8,32,1,6,VK_IMAGE_VIEW_TYPE_3D,1};
    for(unsigned lv=0;lv<6;lv++){unsigned depth=32>>lv;roundtrip(&d,lv,depth-1,1);assert(!bc_region(&d,lv,depth,1,&rd,&rp,&bytes));}
    roundtrip(&d,1,5,3);assert(!bc_region(&d,1,15,2,&rd,&rp,&bytes));
    assert(!bc_region(&d,32,0,1,&rd,&rp,&bytes));
    d.d=16;assert(!bc_region(&d,0,17,1,&rd,&rp,&bytes));
    p=(vkimg_t){NULL,64,64,1,6,1,VK_IMAGE_VIEW_TYPE_2D,0};
    d=(vkimg_t){&p,16,16,1,6,1,VK_IMAGE_VIEW_TYPE_2D,1};
    roundtrip(&d,0,3,2);assert(!bc_region(&d,0,5,2,&rd,&rp,&bytes));
    assert(!bc_region(&d,0,UINT32_MAX,2,&rd,&rp,&bytes));
    puts("BC block roundtrip and invalid subresource rejection PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(code)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
