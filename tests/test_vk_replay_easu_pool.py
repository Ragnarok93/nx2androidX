"""Exercise the actual replay EASU ownership functions against a fault-injected allocator."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
ANDROID=ROOT/"nxnative/dm/android"

class ReplayEasuPool(unittest.TestCase):
    def test_two_slot_retirement_and_pressure(self):
        source=(ANDROID/"gfx_vk_gsr2.c").read_text()
        a=source.index("struct vk_replay_easu_pool {")
        b=source.index("\n}",source.index("int vk_replay_easu_pool_finish(",a))+2
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
typedef uint64_t VkDeviceSize;
typedef struct {uint32_t width,height;} VkExtent2D;
typedef struct {uint64_t image,memory,view;VkExtent2D extent;VkDeviceSize bytes;} temporal_image;
typedef struct {uint64_t image,view;int layout;VkExtent2D extent;} vk_gsr2_output;
typedef struct vk_replay_easu_pool vk_replay_easu_pool;
enum {VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT=4,VK_IMAGE_USAGE_SAMPLED_BIT=8};
#include "gfx_vk_reconstruction_limits.h"
static unsigned allocs,drops,fail; static uint64_t serial;
static int replay_image_make(temporal_image *im,VkExtent2D e,int fmt,int usage,VkDeviceSize budget,VkDeviceSize *used){assert(!im->image&&fmt==VK_FORMAT_R8G8B8A8_UNORM&&usage==12);++allocs;uint64_t bytes=(uint64_t)e.width*e.height*4+4096;if(fail||!dm_recon_fits(budget,*used,bytes))return 0;uint64_t id=++serial;*im=(temporal_image){id,id,id,e,bytes};*used+=bytes;return 1;}
static void gsr2_drop_image(temporal_image *im){assert(im->image);++drops;*im=(temporal_image){0};}
''' + source[a:b] + r'''
int main(void){vk_replay_easu_pool *p=vk_replay_easu_pool_create();assert(p);VkExtent2D e={64,64}, bigger={128,64};unsigned a,b,c;vk_gsr2_output x,y;uint64_t bytes=64*64*4+4096;assert(!vk_replay_easu_pool_acquire(p,e,bytes,1,0,1,&a,&x));assert(!allocs);assert(vk_replay_easu_pool_acquire(p,e,2*bytes,1,0,0,&a,&x));assert(x.layout==VK_IMAGE_LAYOUT_UNDEFINED&&p->bytes==bytes);assert(!vk_replay_easu_pool_finish(p,a,1,0));assert(!vk_replay_easu_pool_trim(p,100));assert(vk_replay_easu_pool_finish(p,a,1,10));assert(vk_replay_easu_pool_acquire(p,e,2*bytes,2,0,0,&b,&y));assert(a!=b&&x.image!=y.image);assert(!vk_replay_easu_pool_acquire(p,e,2*bytes,2,0,0,&c,&y));assert(!vk_replay_easu_pool_destroy(p,9));assert(vk_replay_easu_pool_finish(p,b,0,0));assert(vk_replay_easu_pool_acquire(p,e,2*bytes,3,0,0,&c,&y));assert(c==b&&y.layout==VK_IMAGE_LAYOUT_UNDEFINED&&allocs==2);assert(vk_replay_easu_pool_finish(p,c,1,11));assert(vk_replay_easu_pool_acquire(p,e,2*bytes,4,10,0,&c,&y));assert(c==a&&y.image==x.image&&y.layout==VK_IMAGE_LAYOUT_GENERAL);assert(vk_replay_easu_pool_finish(p,c,0,0));assert(vk_replay_easu_pool_acquire(p,e,2*bytes,5,11,0,&c,&y));assert(y.layout==VK_IMAGE_LAYOUT_GENERAL);assert(vk_replay_easu_pool_finish(p,c,1,12));assert(!vk_replay_easu_pool_acquire(p,e,2*bytes,6,11,1,&c,&y));assert(p->bytes==bytes&&drops==1);assert(!vk_replay_easu_pool_acquire(p,e,bytes-1,7,11,0,&c,&y));assert(p->bytes==bytes);assert(vk_replay_easu_pool_trim(p,12)==1&&!p->bytes);fail=1;assert(!vk_replay_easu_pool_acquire(p,bigger,4*bytes,8,12,0,&c,&y));unsigned n=allocs;assert(!vk_replay_easu_pool_acquire(p,bigger,4*bytes,9,12,0,&c,&y)&&allocs==n);fail=0;assert(vk_replay_easu_pool_acquire(p,e,4*bytes,9,12,0,&c,&y)&&allocs==n+1);assert(vk_replay_easu_pool_finish(p,c,0,0));assert(vk_replay_easu_pool_destroy(p,12));assert(drops==3);puts("retirement, reservation, rejected layout, two-slot cap, budget shrink, critical trim and retry PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(ANDROID),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
