"""Scope indirect dispatch snapshot dependencies to the exact 12-byte scratch range."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class IndirectSnapshotSync(unittest.TestCase):
    def test_exact_barrier_scope(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        dispatch=source.split("static void dispatch(const p_dispatch *d) {",1)[1].split("\n}",1)[0]
        start=dispatch.index("        // The copied counts occupy exactly 12 bytes")
        block=dispatch[start:dispatch.index("        vkCmdDispatchIndirect",start)]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
typedef uint64_t VkBuffer,VkDeviceSize,VkCommandBuffer;
typedef struct {unsigned sType;void *pNext;unsigned srcAccessMask,dstAccessMask;} VkMemoryBarrier;
typedef struct {unsigned sType;void *pNext;unsigned srcAccessMask,dstAccessMask,srcQueueFamilyIndex,dstQueueFamilyIndex;VkBuffer buffer;VkDeviceSize offset,size;} VkBufferMemoryBarrier;
enum {VK_STRUCTURE_TYPE_MEMORY_BARRIER=46,VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER=44,VK_ACCESS_TRANSFER_WRITE_BIT=4096,VK_ACCESS_UNIFORM_READ_BIT=8,VK_ACCESS_SHADER_READ_BIT=32,VK_ACCESS_INDIRECT_COMMAND_READ_BIT=1,VK_PIPELINE_STAGE_TRANSFER_BIT=4096,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT=2048,VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT=2};
#define VK_QUEUE_FAMILY_IGNORED UINT32_MAX
static unsigned calls,globals;static VkBuffer expected;static VkDeviceSize expected_offset;
static void vkCmdPipelineBarrier(VkCommandBuffer cb,unsigned src,unsigned dst,unsigned flags,unsigned nm,const VkMemoryBarrier *m,unsigned nb,const VkBufferMemoryBarrier *b,unsigned ni,const void *im){assert(cb==1&&src==VK_PIPELINE_STAGE_TRANSFER_BIT&&dst==(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT)&&!flags&&!ni&&!im);++calls;if(nm){++globals;assert(m&&nm==1&&!nb&&!b);return;}assert(!m&&nb==1&&b&&b->sType==VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER&&!b->pNext&&b->srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT&&b->dstAccessMask==(VK_ACCESS_UNIFORM_READ_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT)&&b->srcQueueFamilyIndex==UINT32_MAX&&b->dstQueueFamilyIndex==UINT32_MAX&&b->buffer==expected&&b->offset==expected_offset&&b->size==12);}
static void emit(VkCommandBuffer cb,VkBuffer b,VkDeviceSize o){
''' + block + r'''
}
int main(void){for(unsigned i=0;i<10000;i++){expected=1+i%17;expected_offset=(uint64_t)i*4096+512;emit(1,expected,expected_offset);}printf("%u barriers, %u global dependencies\n",calls,globals);assert(calls==10000&&!globals);}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
        self.assertLess(dispatch.index("vk_img_barrier_all(cb)"),dispatch.index("vkCmdCopyBuffer(cb, src[i]"))
        self.assertGreater(dispatch.rindex("vk_img_barrier_all(cb)"),dispatch.index("vkCmdDispatchIndirect(cb, b, o)"))
