"""Defer initialization only for complete, successfully staged native uploads."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class PackagedUploadInit(unittest.TestCase):
    def test_staging_outcomes(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_tex.c").read_text()
        def function(signature):
            i=source.index(signature)
            return source[i:source.index("\n}",i)+2]
        body=function("static void linear_upload_prepare(")+"\n"+function("static int pkg_defer_initialization(")
        upload=function("static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {")
        self.assertIn("int sparse = sparse_tex(t);",upload)
        self.assertIn("if ((im->pkg_sparse = sparse))",upload)
        self.assertIn("int defer_init = pkg_defer_initialization(im,f,sparse);",upload)
        self.assertIn("if (!defer_init) vk_tex_prepare(cb, im);",upload)
        linear_guard=upload.index("!vk_linear_span(")
        linear_failure=upload.index("if (defer_init) vk_tex_prepare(cb,im);",linear_guard)
        deswizzle=upload.index("nvn_deswizzle(")
        deswizzle_failure=upload.index("if (defer_init) vk_tex_prepare(cb,im);",deswizzle)
        self.assertLess(linear_guard,linear_failure)
        self.assertLess(linear_failure,upload.index("vk_scratch_try(slab,"))
        self.assertIn("goto finish;",upload[linear_failure:upload.index("vk_scratch_try(slab,")])
        self.assertLess(deswizzle,deswizzle_failure)
        self.assertLess(deswizzle_failure,upload.index("if (defer_init) linear_upload_prepare(cb,im,f,im->w);"))
        self.assertLess(upload.index("if (defer_init) linear_upload_prepare(cb,im,f,im->w);"),upload.index("vkCmdCopyBufferToImage(cb, sb,"))
        self.assertIn("vk_tex_note_content_write(im, VK_CONTENT_CPU);",upload)
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
#define VK_IMAGE_LAYOUT_UNDEFINED 0
#define VK_IMAGE_LAYOUT_GENERAL 1
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT 2
#define VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER 45
#define VK_ACCESS_TRANSFER_WRITE_BIT 4096
#define VK_QUEUE_FAMILY_IGNORED UINT32_MAX
#define VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT 1
#define VK_PIPELINE_STAGE_TRANSFER_BIT 4096
typedef uint64_t VkCommandBuffer;
typedef struct {unsigned aspectMask,baseMipLevel,levelCount,baseArrayLayer,layerCount;} VkImageSubresourceRange;
typedef struct {unsigned sType; const void *pNext; unsigned srcAccessMask,dstAccessMask,oldLayout,newLayout,srcQueueFamilyIndex,dstQueueFamilyIndex;uint64_t image;VkImageSubresourceRange subresourceRange;} VkImageMemoryBarrier;
typedef struct {unsigned vk,bw,bh,bpb,dec,compressed;} vkfmt_t;
typedef struct {unsigned layout,novl,samples,levels,layers,d,w,h,aspect,usage,fmt;void *rs_backing,*bc_of,*bc_draw; struct{unsigned bpb;} plain_alias_layout;uint64_t img;} vkimg_t;
static unsigned clears,barriers,copies;
static void vk_tex_prepare(VkCommandBuffer cb,vkimg_t *im){assert(cb==1);if(im->layout!=1){clears++;im->layout=1;}}
static void vkCmdPipelineBarrier(VkCommandBuffer cb,unsigned st,unsigned dt,unsigned flags,unsigned mn,const void *m,unsigned bn,const void *bb,unsigned in,const VkImageMemoryBarrier *b){assert(cb==1&&st==1&&dt==4096&&!flags&&!mn&&!m&&!bn&&!bb&&in==1);assert(b->sType==45&&!b->pNext&&!b->srcAccessMask&&b->dstAccessMask==4096&&b->oldLayout==0&&b->newLayout==1&&b->srcQueueFamilyIndex==UINT32_MAX&&b->dstQueueFamilyIndex==UINT32_MAX&&b->image==5);assert(b->subresourceRange.aspectMask==1&&!b->subresourceRange.baseMipLevel&&b->subresourceRange.levelCount==1&&!b->subresourceRange.baseArrayLayer&&b->subresourceRange.layerCount==1);barriers++;}
''' + body + r'''
static void staged(vkimg_t *im,vkfmt_t *f,int sparse,int fail){
    int deferred=pkg_defer_initialization(im,f,sparse);
    if(!deferred)vk_tex_prepare(1,im);
    if(fail){if(deferred)vk_tex_prepare(1,im);return;}
    if(deferred)linear_upload_prepare(1,im,f,im->w);
    assert(im->layout==1);copies++;
}
int main(void){
 for(unsigned mask=0;mask<262144;mask++)for(int fail=0;fail<2;fail++){
 vkimg_t im={.samples=1,.levels=1,.layers=1,.d=1,.w=128,.h=64,.aspect=1,.usage=2,.fmt=9,.img=5};vkfmt_t f={.vk=9,.bw=1,.bh=1,.bpb=4};
 if(mask&1)im.rs_backing=&im;if(mask&2)im.bc_of=&im;if(mask&4)im.bc_draw=&im;if(mask&8)im.novl=1;if(mask&16)im.plain_alias_layout.bpb=4;if(mask&32)im.samples=4;if(mask&64)im.levels=2;if(mask&128)im.layers=2;if(mask&256)im.d=2;if(mask&512)im.w=0;if(mask&1024)im.aspect=2;if(mask&2048)im.usage=0;if(mask&4096)f.dec=1;if(mask&8192)f.compressed=1;if(mask&16384)f.vk=10;if(mask&32768)f.bpb=0;if(mask&65536)f.bw=4;
 clears=barriers=copies=0;staged(&im,&f,!!(mask&131072),fail);assert(im.layout==1);assert(clears==(!!mask||fail)&&barriers==(!mask&&!fail)&&copies==!fail);
 }
 puts("524288 modeled staging outcomes: successful full overwrite and failure clear PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-Wno-misleading-indentation","-O2","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
