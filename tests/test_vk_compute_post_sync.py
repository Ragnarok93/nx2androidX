"""Direct dispatches with no image publication scope their post-dispatch producer stages."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class ComputePostSync(unittest.TestCase):
    def test_exact_scope_and_conservative_fallback(self):
        source=(A/"gfx_vk_exec.c").read_text()
        dispatch=source.split("static void dispatch(const p_dispatch *d) {",1)[1].split("\n}",1)[0]
        a=dispatch.index("    if (!g_x_nodispbar)")
        b=dispatch.index("    if (crumbs_on())",a)
        block=dispatch[a:b]
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
typedef uintptr_t VkCommandBuffer;
typedef struct {unsigned sType;void *pNext;unsigned srcAccessMask,dstAccessMask;} VkMemoryBarrier;
enum {VK_STRUCTURE_TYPE_MEMORY_BARRIER=46,VK_ACCESS_SHADER_WRITE_BIT=0x40,VK_ACCESS_MEMORY_READ_BIT=0x8000,VK_ACCESS_MEMORY_WRITE_BIT=0x10000,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT=0x800,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT=0x10000};
static unsigned full,scoped;
static void vk_img_barrier_all(VkCommandBuffer cb){assert(cb==1);++full;}
static void vkCmdPipelineBarrier(VkCommandBuffer cb,unsigned src,unsigned dst,unsigned flags,unsigned nm,const VkMemoryBarrier *m,unsigned nb,const void *b,unsigned ni,const void *im){assert(cb==1&&src==VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT&&dst==VK_PIPELINE_STAGE_ALL_COMMANDS_BIT&&!flags&&nm==1&&m&&m->sType==VK_STRUCTURE_TYPE_MEMORY_BARRIER&&!m->pNext&&m->srcAccessMask==VK_ACCESS_SHADER_WRITE_BIT&&m->dstAccessMask==(VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT)&&!nb&&!b&&!ni&&!im);++scoped;}
typedef struct {uint64_t ind;} p_dispatch;
static unsigned g_compute_image_count;
static int g_compute_image_overflow,g_pd_state,g_rs_audit,g_rs_replay,g_x_nodispbar,g_x_tracepass=-1,g_x_nobc;
static struct {int usage;} g_sc;
static void test(const p_dispatch *d){VkCommandBuffer cb=1;
''' + block + r'''
}
int main(void){(void)vkCmdPipelineBarrier; p_dispatch d={0}; for(unsigned i=0;i<10000;i++)test(&d);printf("10000 eligible: %u full, %u scoped\n",full,scoped);fflush(stdout);assert(!full&&scoped==10000);for(unsigned mask=0;mask<1024;mask++){d.ind=mask&1;g_compute_image_count=mask&2;g_compute_image_overflow=mask&4;g_pd_state=mask&8;g_sc.usage=mask&16;g_rs_audit=mask&32;g_rs_replay=mask&64;g_x_tracepass=mask&128?-2:-1;g_x_nobc=mask&256;g_x_nodispbar=mask&512;unsigned a=full,b=scoped;test(&d);assert(full-a==(!g_x_nodispbar&&!!(mask&511)));assert(scoped-b==(!g_x_nodispbar&&!(mask&511)));}puts("1024 eligibility/override combinations PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
        self.assertLess(dispatch.index("vk_tex_bc_alias_flush(cb)"),dispatch.index("vk_img_barrier_all(cb)"))
        self.assertLess(dispatch.index("vk_img_barrier_all(cb)"),dispatch.index("compute_bind(cb"))
        self.assertLess(dispatch.index("compute_images_written()"),a)
        self.assertLess(dispatch.index("pass_dump_aliases()"),a)
