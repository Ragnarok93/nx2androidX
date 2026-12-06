"""BC stand-in fill and copyback preserve bytes with exact private scratch dependencies."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class BcScratchSync(unittest.TestCase):
    def test_roundtrip_and_scope(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        def fn(name):
            a=source.index("static void "+name+"(")
            return source[a:source.index("\n}",a)+2]
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
typedef uint64_t VkBuffer,VkDeviceSize,VkCommandBuffer;
typedef struct {uint64_t bufferOffset;} VkBufferImageCopy;
typedef struct {unsigned sType;void *pNext;unsigned srcAccessMask,dstAccessMask,srcQueueFamilyIndex,dstQueueFamilyIndex;VkBuffer buffer;VkDeviceSize offset,size;} VkBufferMemoryBarrier;
enum {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER=44,VK_ACCESS_TRANSFER_READ_BIT=0x800,VK_ACCESS_TRANSFER_WRITE_BIT=0x1000,VK_PIPELINE_STAGE_TRANSFER_BIT=0x1000,VK_IMAGE_LAYOUT_UNDEFINED=0,VK_IMAGE_LAYOUT_GENERAL=1,VK_CONTENT_GPU=1};
#define VK_QUEUE_FAMILY_IGNORED UINT32_MAX
typedef struct vkimg {struct vkimg *bc_of;unsigned img,layout,gpu_w;} vkimg_t;
static struct {vkimg_t *im;uint32_t bc_lv,bc_ly,bc_nly;} P_att[8];
static unsigned P_color_cleared,P_color_drawn,global,scoped,phase,prepared,marked,transfers;
static unsigned fail;
static uint64_t size,offset;
static unsigned char data[2][8192], scratch[8192];
static int bc_region(vkimg_t *d,uint32_t lv,uint32_t ly,uint32_t n,VkBufferImageCopy *rd,VkBufferImageCopy *rp,VkDeviceSize *bytes){(void)d;(void)lv;(void)ly;(void)n;*rd=*rp=(VkBufferImageCopy){0};*bytes=size;return fail!=1;}
static void *vk_scratch(VkDeviceSize n,VkDeviceSize align,VkBuffer *b,VkDeviceSize *o){assert(n==size&&align==16);*b=7;*o=offset;return fail==2?NULL:scratch;}
static VkCommandBuffer vk_cmd(void){return 1;}
static void vk_tex_prepare(VkCommandBuffer cb,vkimg_t *p){assert(cb==1&&p->img==1);prepared++;}
static void vk_tex_note_content_write(vkimg_t *p,unsigned kind){assert(p->img==1&&kind==VK_CONTENT_GPU);marked++;}
static void vk_img_barrier_all(VkCommandBuffer cb){assert(cb==1);assert(phase==0||phase==2||phase==4);phase=phase==4?0:phase+1;global++;}
static void vkCmdPipelineBarrier(VkCommandBuffer cb,unsigned src,unsigned dst,unsigned dep,unsigned nm,const void *mb,unsigned nb,const VkBufferMemoryBarrier *b,unsigned ni,const void *im){assert(cb==1&&src==VK_PIPELINE_STAGE_TRANSFER_BIT&&dst==VK_PIPELINE_STAGE_TRANSFER_BIT&&!dep&&!nm&&!mb&&nb==1&&b&&!ni&&!im);assert(b->sType==VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER&&!b->pNext&&b->srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT&&b->dstAccessMask==VK_ACCESS_TRANSFER_READ_BIT&&b->srcQueueFamilyIndex==UINT32_MAX&&b->dstQueueFamilyIndex==UINT32_MAX&&b->buffer==7&&b->offset==offset&&b->size==size);assert(phase==2);phase=3;scoped++;}
static void vkCmdCopyImageToBuffer(VkCommandBuffer cb,unsigned img,unsigned layout,VkBuffer b,unsigned count,const VkBufferImageCopy *r){assert(cb==1&&img>=1&&img<=2&&layout==1&&b==7&&count==1&&r->bufferOffset==offset&&phase==1);memcpy(scratch,data[img-1],size);phase=2;transfers++;}
static void vkCmdCopyBufferToImage(VkCommandBuffer cb,VkBuffer b,unsigned img,unsigned layout,unsigned count,const VkBufferImageCopy *r){assert(cb==1&&img>=1&&img<=2&&layout==1&&b==7&&count==1&&r->bufferOffset==offset&&phase==3);memcpy(data[img-1],scratch,size);phase=4;transfers++;}
''' + "\n".join(fn(name) for name in ("bc_scratch_barrier","bc_fill","bc_draw_back")) + r'''
int main(void){(void)vkCmdPipelineBarrier;vkimg_t p={NULL,1,1,0},d={&p,2,1,0};P_att[0].im=&d;P_color_drawn=1;size=8;offset=4096;bc_draw_back(0);assert(!global&&!transfers);p.layout=0;bc_fill(&d,0,0,1);assert(!global);p.layout=1;for(fail=1;fail<=2;fail++){bc_fill(&d,0,0,1);bc_draw_back(1);assert(!global&&!scoped&&!transfers&&!marked);}fail=0;for(unsigned i=0;i<10000;i++){size=8*(1+i%1024);offset=4096+16*(uint64_t)i;for(size_t j=0;j<sizeof data[0];j++)data[0][j]=(unsigned char)(j*19+i);memset(data[1],0,sizeof data[1]);bc_fill(&d,0,0,1);assert(!memcmp(data[0],data[1],size));data[1][size-1]^=255;bc_draw_back(1);assert(!memcmp(data[0],data[1],size));assert(!phase);}printf("%u global barriers, %u scoped barriers, %u image transfers, %u parent publications\n",global,scoped,transfers,marked);fflush(stdout);assert(global==40000&&scoped==20000&&transfers==40000&&marked==10000&&prepared==10000&&p.gpu_w);return 0;}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
