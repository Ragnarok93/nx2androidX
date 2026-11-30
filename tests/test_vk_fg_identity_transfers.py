"""Verify native matching-format LSFG input and generated output transfer selection."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative/dm/android"


def extract(source, prefix):
    start = source.index(prefix)
    return source[start:source.index("\n}", start)+2]


class IdentityTransfers(unittest.TestCase):
    def test_input_and_generated_output_copy_selection(self):
        present = (ANDROID / "gfx_vk_present.c").read_text()
        fg = (ANDROID / "dm_framegen.c").read_text()
        chain = (ANDROID / "lsfg/lsfg_chain.c").read_text()
        # Null metadata is only used for generated output, whose allocation
        # must keep the same transfer format assumed by the presenter.
        self.assertEqual(present.count("present_one(NULL,"), 1)
        self.assertIn("present_one(NULL, gen[g]", present)
        output = extract(fg, "static int out_new(")
        self.assertIn(".format = VK_FORMAT_R8G8B8A8_UNORM", output)
        self.assertIn("VK_IMAGE_USAGE_TRANSFER_SRC_BIT", output)
        self.assertIn("#define LSFG_FORMAT VK_FORMAT_R8G8B8A8_UNORM", chain)
        self.assertIn("c->frames[i]=make(c,ext,LSFG_FORMAT)", chain)
        self.assertIn("fg_record_input(cb, im, lsfg_chain_input(record_chain, record_count)", fg)
        self.assertIn("fg_record_input(cb, im, lsfg_chain_input(F.graph.extra,index)", fg)
        code = r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
typedef uintptr_t VkImage,VkCommandBuffer;
typedef int VkFormat;
typedef struct{VkImage img; VkFormat fmt; int samples;} vkimg_t;
typedef struct{uint32_t aspectMask,mipLevel,baseArrayLayer,layerCount;} VkImageSubresourceLayers;
typedef struct{int32_t x,y,z;} VkOffset3D;
typedef struct{uint32_t width,height,depth;} VkExtent3D;
typedef struct{VkImageSubresourceLayers srcSubresource;VkOffset3D srcOffset;VkImageSubresourceLayers dstSubresource;VkOffset3D dstOffset;VkExtent3D extent;} VkImageCopy;
typedef struct{VkImageSubresourceLayers srcSubresource;VkOffset3D srcOffsets[2];VkImageSubresourceLayers dstSubresource;VkOffset3D dstOffsets[2];} VkImageBlit;
enum{VK_FORMAT_R8G8B8A8_UNORM=37,VK_FORMAT_R8G8B8A8_SRGB=43,VK_FORMAT_B8G8R8A8_UNORM=44,VK_IMAGE_ASPECT_COLOR_BIT=1,VK_IMAGE_LAYOUT_GENERAL=1,VK_FILTER_NEAREST=0};
static VkFormat g_sfmt=VK_FORMAT_R8G8B8A8_UNORM;
static unsigned copies,blits;static VkImageCopy copied;static VkImageBlit blitted;
static void vkCmdCopyImage(VkCommandBuffer cb,VkImage src,int sl,VkImage dst,int dl,uint32_t n,const VkImageCopy *c){
    assert(cb==1&&src==2&&dst==3&&sl==1&&dl==1&&n==1);copies++;copied=*c;
}
static void blit(VkCommandBuffer cb,VkImage src,int sl,VkImage dst,int dl,uint32_t n,const VkImageBlit *b,int filter){
    assert(cb==1&&src==2&&dst==3&&sl==1&&dl==1&&n==1&&filter==VK_FILTER_NEAREST);blits++;blitted=*b;
}
static struct{void (*vkCmdBlitImage)(VkCommandBuffer,VkImage,int,VkImage,int,uint32_t,const VkImageBlit*,int);} vk={blit};
''' + extract(present, "static int present_exact_copy(") + "\n" + extract(fg, "static void fg_record_input(") + r'''
int main(void){
    vkimg_t im={2,VK_FORMAT_R8G8B8A8_UNORM,1};
    assert(present_exact_copy(&im,2,1920,1080,1920,1080,0));
    assert(!present_exact_copy(&im,4,1920,1080,1920,1080,0));
    assert(present_exact_copy(NULL,22,1920,1080,1920,1080,0));
    assert(!present_exact_copy(NULL,0,1920,1080,1920,1080,0));
    assert(!present_exact_copy(NULL,22,1280,720,1920,1080,0));
    assert(!present_exact_copy(NULL,22,1920,1080,1920,1080,1));
    assert(!present_exact_copy(NULL,22,0,0,0,0,0));
    assert(!present_exact_copy(NULL,22,-1,1080,UINT32_MAX,1080,0));
    g_sfmt=VK_FORMAT_R8G8B8A8_SRGB;
    assert(!present_exact_copy(NULL,22,1920,1080,1920,1080,0));
    assert(!present_exact_copy(&im,2,1920,1080,1920,1080,0));
    im.fmt=g_sfmt;assert(present_exact_copy(&im,2,1920,1080,1920,1080,0));
    g_sfmt=VK_FORMAT_B8G8R8A8_UNORM;
    assert(!present_exact_copy(NULL,22,1920,1080,1920,1080,0));
    im.fmt=VK_FORMAT_R8G8B8A8_UNORM;
    fg_record_input(1,&im,3,0,0,1920,1080,0);
    assert(copies==1&&blits==0&&copied.extent.width==1920&&copied.extent.height==1080&&copied.extent.depth==1);
    fg_record_input(1,&im,3,16,32,1280,720,0);
    assert(copies==2&&blits==0&&copied.srcOffset.x==16&&copied.srcOffset.y==32&&copied.extent.width==1280&&copied.extent.height==720);
    fg_record_input(1,&im,3,16,32,1280,720,1);
    assert(copies==2&&blits==1&&blitted.srcOffsets[0].y==752&&blitted.srcOffsets[1].y==32);
    im.fmt=VK_FORMAT_R8G8B8A8_SRGB;
    fg_record_input(1,&im,3,0,0,1920,1080,0);assert(blits==2&&copies==2);
    im.fmt=VK_FORMAT_B8G8R8A8_UNORM;
    fg_record_input(1,&im,3,0,0,1920,1080,0);assert(blits==3&&copies==2);
    puts("LSFG identity transfers PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/"case.c";src.write_text(code);exe=src.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror",
                            str(src),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
