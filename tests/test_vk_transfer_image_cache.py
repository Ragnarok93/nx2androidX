"""Private transfer images reuse after ordered copy completion or fence retirement."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class TransferImageCache(unittest.TestCase):
    def test_bounded_reuse_and_retirement(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        start=source.index("// Replay-thread-owned cache of private, individually allocated transfer images.")
        end=source.index("static VkImage transfer_image(VkCommandBuffer cb",start)
        body=source[start:end]
        transfer=source[end:source.index("\n}",end)+2]
        self.assertIn("transfer_cache_acquire(fmt,w,h,fence,cap)",transfer)
        self.assertIn("if (sub) vk_defer_free_image_sub(im, sub);",transfer)
        self.assertIn("else if (r || !transfer_cache_keep",transfer)
        self.assertIn("VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL",transfer)
        self.assertIn("if (source_ticket) transfer_image_trim();",source)
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkImage,VkDeviceMemory;typedef uint32_t VkFormat;
#define VK_NULL_HANDLE 0
#define CACHE_MIB UINT64_C(1048576)
static unsigned destroys,frees; static uint64_t retired,now,executed;
static struct {int dev;} V;
typedef struct {int fresh;uint64_t down_cap;} dm_fg_pressure_report;
static dm_fg_pressure_report pressure={1,16*CACHE_MIB};
static dm_fg_pressure_report vk_fg_pressure_snapshot(void){return pressure;}
static uint64_t vk_fence_done(void){return retired;}
static uint64_t vk_gpu_execution_done(void){return executed;}
static uint64_t mtl_last_fence(void){return now-1;}
static void vkDestroyImage(int dev,VkImage im,const void *p){(void)dev;assert(im&&!p);destroys++;}
static void vkFreeMemory(int dev,VkDeviceMemory mem,const void *p){(void)dev;assert(mem&&!p);frees++;}
''' + body + r'''
int main(void){
 now=1;assert(!transfer_cache_take(9,1280,720,now,retired,pressure.down_cap));
 assert(transfer_cache_keep(1,2,9,1280,720,4*CACHE_MIB,now));
 assert(!transfer_cache_take(9,1280,720,now,retired,pressure.down_cap));
 transfer_cache_release(1,now+1); // wrong fence cannot release
 assert(!transfer_cache_take(9,1280,720,now,retired,pressure.down_cap));
 transfer_cache_release(1,now);
 assert(transfer_cache_take(9,1280,720,now,retired,pressure.down_cap)==1);
 assert(!transfer_cache_take(9,1280,720,now,retired,pressure.down_cap)); // reserved again
 transfer_cache_release(1,now);
 now=2;assert(!transfer_cache_take(9,1280,720,now,retired,pressure.down_cap));
 retired=1;assert(!transfer_cache_take(10,1280,720,now,retired,pressure.down_cap));assert(!transfer_cache_take(9,1281,720,now,retired,pressure.down_cap));
 assert(transfer_cache_take(9,1280,720,now,retired,pressure.down_cap)==1);
 assert(!transfer_cache_take(9,1280,720,now,retired,pressure.down_cap));
 pressure.down_cap=0;transfer_image_trim();assert(!destroys&&transfer_cache_bytes==4*CACHE_MIB);
 retired=2;transfer_image_trim();assert(destroys==1&&frees==1&&!transfer_cache_bytes);
 pressure.down_cap=16*CACHE_MIB;now=3;for(unsigned i=0;i<4;i++)assert(transfer_cache_keep(10+i,20+i,9,640,480,4*CACHE_MIB,now));
 assert(!transfer_cache_keep(30,40,9,640,480,1,now));assert(!transfer_cache_keep(30,40,9,640,480,17*CACHE_MIB,now));
 retired=3;now=124;transfer_image_trim();assert(destroys==5&&frees==5&&!transfer_cache_bytes);
 for(unsigned i=0;i<10000;i++){now=125+i;retired=now-2;VkImage im=transfer_cache_take(9,1280,720,now,retired,pressure.down_cap);if(!im)assert(transfer_cache_keep(100+i,200+i,9,1280,720,4*CACHE_MIB,now));assert(transfer_cache_bytes<=8*CACHE_MIB);}
 assert(transfer_cache_bytes==8*CACHE_MIB);pressure.fresh=0;retired=now;transfer_image_trim();assert(!transfer_cache_bytes&&destroys==7&&frees==7);
 // Under a zero idle cache budget, an existing required temporary can
 // still serve subsequent ordered transfers in the same submission.
 pressure.fresh=1;pressure.down_cap=0;now++;retired=now-1;
 assert(transfer_cache_keep(501,502,9,1280,720,4*CACHE_MIB,now));
 assert(!transfer_cache_take(9,1280,720,now,retired,0));
 transfer_cache_release(501,now);
 assert(transfer_cache_take(9,1280,720,now,retired,0)==501);
 assert(!transfer_cache_take(9,1280,720,now,retired,0));
 assert(!transfer_cache_keep(503,504,9,1280,720,13*CACHE_MIB,now));
 transfer_cache_release(501,now);
 assert(!transfer_cache_take(9,1280,720,now+1,retired,0));
 transfer_image_trim();assert(transfer_cache_bytes==4*CACHE_MIB&&destroys==7);
 retired=now;now++;
 assert(!transfer_cache_take(9,1280,720,now,retired,0));
 transfer_image_trim();assert(!transfer_cache_bytes&&destroys==8&&frees==8);
 // Driver execution can complete before unrelated CPU retirement.
 pressure.down_cap=16*CACHE_MIB;
 now++;executed=retired=now-1;
 assert(transfer_cache_keep(601,602,9,1280,720,4*CACHE_MIB,now));
 now++;assert(!transfer_cache_acquire(9,1280,720,now,pressure.down_cap));
 executed=now-1;
 assert(retired<executed);
 assert(transfer_cache_acquire(9,1280,720,now,pressure.down_cap)==601);
 assert(!transfer_cache_acquire(9,1280,720,now,pressure.down_cap));
 pressure.down_cap=0;executed=now;
 transfer_image_trim();assert(destroys==8&&transfer_cache_bytes==4*CACHE_MIB);
 retired=now;transfer_image_trim();assert(destroys==9&&frees==9&&!transfer_cache_bytes);
 puts("10000 reuse cycles, exact key, execution/retirement split, cap and pressure PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
