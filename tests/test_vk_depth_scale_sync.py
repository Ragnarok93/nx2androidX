"""Scaled depth copy keeps guest boundaries and scopes internal scratch dependencies."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"
class DepthScaleSync(unittest.TestCase):
    def test_private_buffer_barrier(self):
        source=(A/"gfx_vk_exec.c").read_text()
        a=source.index("static void depth_scale_barrier(")
        helper=source[a:source.index("\n}",a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
typedef uint64_t VkBuffer, VkCommandBuffer, VkDeviceSize;
typedef uint32_t VkPipelineStageFlags, VkAccessFlags;
enum {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER=44,VK_PIPELINE_STAGE_TRANSFER_BIT=0x1000,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT=0x800,VK_ACCESS_TRANSFER_WRITE_BIT=0x1000,VK_ACCESS_SHADER_READ_BIT=0x20,VK_ACCESS_SHADER_WRITE_BIT=0x40,VK_ACCESS_TRANSFER_READ_BIT=0x800};
#define VK_QUEUE_FAMILY_IGNORED UINT32_MAX
#define VK_WHOLE_SIZE UINT64_MAX
typedef struct {int sType;void *pNext;VkAccessFlags srcAccessMask,dstAccessMask;uint32_t srcQueueFamilyIndex,dstQueueFamilyIndex;VkBuffer buffer;VkDeviceSize offset,size;} VkBufferMemoryBarrier;
static unsigned calls,global;static VkPipelineStageFlags src,dst;static VkBufferMemoryBarrier last;
static void vkCmdPipelineBarrier(VkCommandBuffer cb,VkPipelineStageFlags s,VkPipelineStageFlags d,unsigned dep,unsigned mem,const void *mb,unsigned nb,const VkBufferMemoryBarrier *b,unsigned ni,const void *ib){assert(cb==17&&!dep&&!mem&&!mb&&nb==1&&b&&!ni&&!ib);src=s;dst=d;last=*b;++calls;}
static void vk_img_barrier_all(VkCommandBuffer cb){assert(cb==17);++global;}
''' + helper + r'''
int main(void){(void)vk_img_barrier_all;(void)vkCmdPipelineBarrier;for(unsigned i=0;i<10000;i++){VkBuffer b=100+i;depth_scale_barrier(17,b,1);assert(src==VK_PIPELINE_STAGE_TRANSFER_BIT&&dst==VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);assert(last.srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT&&last.dstAccessMask==VK_ACCESS_SHADER_READ_BIT);assert(last.buffer==b&&last.offset==0&&last.size==VK_WHOLE_SIZE&&last.sType==VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER&&!last.pNext&&last.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED&&last.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED);depth_scale_barrier(17,b+10000,0);assert(src==VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT&&dst==VK_PIPELINE_STAGE_TRANSFER_BIT&&last.srcAccessMask==VK_ACCESS_SHADER_WRITE_BIT&&last.dstAccessMask==VK_ACCESS_TRANSFER_READ_BIT&&last.buffer==b+10000&&last.offset==0&&last.size==VK_WHOLE_SIZE&&last.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED&&last.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED);}assert(calls==20000&&!global);printf("%u scoped barriers, %u global barriers in private helper PASS\n",calls,global);}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
    def test_depth_and_stencil_command_order(self):
        source=(A/"gfx_vk_exec.c").read_text()
        body=source.split("static int depth_scale(",1)[1].split("\n}",1)[0]
        commands=["vkCmdCopyImageToBuffer(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, g_dsc.b[0], 1, &r); depth_scale_barrier(cb, g_dsc.b[0], 1);",
                  "vkCmdDispatch(cb, gx, gy, 1); depth_scale_barrier(cb, g_dsc.b[1], 0);",
                  "vkCmdCopyBufferToImage(cb, g_dsc.b[1], d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &w); vk_img_barrier_all(cb);"]
        self.assertEqual([body.index(x) for x in commands],sorted(body.index(x) for x in commands))
        self.assertEqual(body.count("vk_img_barrier_all(cb)"),1)
        caller=source.split("static void copy_t2t(",1)[1].split("\n}",1)[0]
        self.assertLess(caller.index("vk_img_barrier_all(cb)"),caller.index("if (depth_scale(cb"))
        shader=(A/"shaders/depthscale.comp").read_text()
        self.assertIn("readonly buffer Src",shader)
        self.assertIn("writeonly buffer Dst",shader)
