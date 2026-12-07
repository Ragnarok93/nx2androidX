"""Private format-conversion image dependencies are scoped, guest publication is not."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class TransferImageSync(unittest.TestCase):
    def test_private_image_dependencies(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        start=source.index("static void transfer_image_read_barrier(")
        body=source[start:source.index("\n}",start)+2]
        copy=source.split("static void copy_t2t(const p_copy_t2t *c) {",1)[1].split("\n}",1)[0]
        self.assertIn("vkCmdResolveImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, tmp, VK_IMAGE_LAYOUT_GENERAL, 1, &r); transfer_image_read_barrier(cb, tmp);",copy)
        self.assertIn("vkCmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, si, VK_IMAGE_LAYOUT_GENERAL, 1, &cp); transfer_image_read_barrier(cb, si);",copy)
        self.assertIn("if (di != d->img) { transfer_image_read_barrier(cb, di); vkCmdCopyImage(",copy)
        self.assertLess(copy.index("vk_img_barrier_all(cb);"),copy.index("transfer_image_read_barrier("))
        self.assertLess(copy.rindex("vk_img_barrier_all(cb);"),copy.index("transfer_cache_release(release_src,fence)"))
        self.assertLess(copy.rindex("vk_img_barrier_all(cb);"),copy.index("transfer_cache_release(release_dst,fence)"))
        self.assertIn("plain_alias_certify_transfer(d, alias_complete);",copy)
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
typedef uint64_t VkCommandBuffer; typedef uint64_t VkImage;
typedef struct {unsigned aspectMask,baseMipLevel,levelCount,baseArrayLayer,layerCount;} VkImageSubresourceRange;
typedef struct {unsigned sType; const void *pNext; unsigned srcAccessMask,dstAccessMask,oldLayout,newLayout,srcQueueFamilyIndex,dstQueueFamilyIndex; VkImage image; VkImageSubresourceRange subresourceRange;} VkImageMemoryBarrier;
enum {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER=45,VK_ACCESS_TRANSFER_WRITE_BIT=4096,VK_ACCESS_TRANSFER_READ_BIT=2048,VK_IMAGE_LAYOUT_GENERAL=1,VK_IMAGE_ASPECT_COLOR_BIT=1,VK_PIPELINE_STAGE_TRANSFER_BIT=4096};
#define VK_QUEUE_FAMILY_IGNORED UINT32_MAX
static unsigned global_count,scoped_count; static VkImage expected;
static void vk_img_barrier_all(VkCommandBuffer cb){assert(cb==1);global_count++;}
static void vkCmdPipelineBarrier(VkCommandBuffer cb,unsigned src,unsigned dst,unsigned flags,unsigned mn,const void *m,unsigned bn,const void *b,unsigned in,const VkImageMemoryBarrier *im){assert(cb==1&&src==VK_PIPELINE_STAGE_TRANSFER_BIT&&dst==VK_PIPELINE_STAGE_TRANSFER_BIT&&!flags&&!mn&&!m&&!bn&&!b&&in==1);assert(im->sType==VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER&&!im->pNext&&im->srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT&&im->dstAccessMask==VK_ACCESS_TRANSFER_READ_BIT&&im->oldLayout==VK_IMAGE_LAYOUT_GENERAL&&im->newLayout==VK_IMAGE_LAYOUT_GENERAL&&im->srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED&&im->dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED&&im->image==expected);VkImageSubresourceRange r=im->subresourceRange;assert(r.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&!r.baseMipLevel&&r.levelCount==1&&!r.baseArrayLayer&&r.layerCount==1);scoped_count++;}
''' + body + r'''
int main(void){(void)vkCmdPipelineBarrier;for(unsigned i=0;i<10000;i++){vk_img_barrier_all(1);expected=2+i*3;transfer_image_read_barrier(1,expected);expected++;transfer_image_read_barrier(1,expected);expected++;transfer_image_read_barrier(1,expected);vk_img_barrier_all(1);}printf("global %u scoped %u\n",global_count,scoped_count);assert(global_count==20000&&scoped_count==30000);}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
