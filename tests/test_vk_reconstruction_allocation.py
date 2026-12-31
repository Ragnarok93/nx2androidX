"""Run the production spatial allocation/fallback block with a fault-injected allocator.

This is a host control-flow test, not Vulkan image or shader validation.
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]

class ReconstructionAllocation(unittest.TestCase):
    def test_mandatory_images_precede_optional_sharpening(self):
        header=(ROOT/'nxnative/dm/android/gfx_vk_spatial.h').read_text()
        match=header[header.index('static int spatial_image_matches('):header.index('static int spatial_image_ready(')]
        start=header.index('    int wants_post = (mode == SP_BILINEAR || flow)')
        end=header.index('    if (direct || native_direct) {',start)
        block=header[start:end]
        failed=header.index("recovery_failed:",end)
        cleanup=header[failed:header.index("\n}",failed)]
        source=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "gfx_vk_reconstruction_limits.h"
#include "spatial_upscaler.h"
typedef unsigned VkFormat, VkImageUsageFlags;
typedef struct { unsigned width, height; } VkExtent2D;
enum { SP_SOURCE, SP_INTERMEDIATE, SP_OUTPUT, SP_RCAS, SP_IMAGE_COUNT=3 };
enum { VK_IMAGE_USAGE_TRANSFER_SRC_BIT=1, VK_IMAGE_USAGE_TRANSFER_DST_BIT=2,
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT=4, VK_IMAGE_USAGE_SAMPLED_BIT=8,
       VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT=16 };
#define SP_TEMPORAL 1
typedef struct { struct { int img; unsigned w,h,fmt; } texture;
    VkFormat view_fmt; VkImageUsageFlags usage; uint64_t last_use; unsigned bytes; int display_view_failed; } spatial_image;
static VkFormat g_sfmt=37;
static struct { spatial_image image[SP_IMAGE_COUNT]; dm_recon_shared_retry shared_output_retry; VkExtent2D report_allocated; int supersampling;
    uint64_t report_alloc_wait_ns, rcas_retry_after, retry_after, temporal_inapplicable_ticket; unsigned report_alloc_waits; int image_reclaim_pending; } g_spatial;
static unsigned cap, failure_shared, shared_attempts, evictions, deferred, last_mode, sharpened, direct_available, native_available;
static unsigned first_mandatory, first_optional, attempts, recovery_cancels;
static int busy_image = -1;
static void vk_quality_recovery_temporal_finish(int submitted) { assert(!submitted); ++recovery_cancels; }
'''+match+r'''
static void spatial_image_drop(spatial_image *s) { if(s==&g_spatial.image[SP_INTERMEDIATE] && s->texture.img) ++evictions; *s=(spatial_image){0}; }
static int spatial_wait(uint64_t fence,uint64_t *elapsed,int required) { assert(fence&&!required); ++*elapsed; return 0; }
static int spatial_pipeline_ready(int pass) { (void)pass; return 1; }
static int spatial_flow_rcas_ready(unsigned slot) { assert(!slot);return direct_available; }
static int spatial_drop_retired_resolve(void) { return 0; }
static void spatial_flow_defer(uint64_t ticket) { assert(ticket); ++deferred; }
static void spatial_report(int requested,int active,const char *reason,uint64_t ticket) { (void)requested;(void)reason;(void)ticket;last_mode=active; }
static int spatial_image_ready(int index,unsigned w,unsigned h,VkImageUsageFlags usage,VkFormat fmt) {
    spatial_image *s=&g_spatial.image[index];
    if(spatial_image_matches(s,w,h,usage,fmt))return 1;
    ++attempts;
    if(index==busy_image){g_spatial.image_reclaim_pending=1;return 0;}
    if(index==SP_INTERMEDIATE){if(!first_optional)first_optional=attempts;}
    else if(!first_mandatory)first_mandatory=attempts;
    if(index==SP_OUTPUT && (usage&7)==7){++shared_attempts;if(failure_shared){--failure_shared;return 0;}}
    spatial_image_drop(s);
    unsigned used=0;for(unsigned i=0;i<SP_IMAGE_COUNT;++i)used+=g_spatial.image[i].bytes;
    unsigned bytes=index==SP_SOURCE?20:40;
    if(used+bytes>cap)return 0;
    *s=(spatial_image){.texture={1,w,h,g_sfmt},.view_fmt=fmt,.usage=usage,.bytes=bytes,.last_use=1};
    return 1;
}
static spatial_image *run(int requested,int flow,float sharpness,unsigned w,uint64_t ticket) {
    int mode=flow?SP_SGSR2:requested;
    unsigned h=1080,iw=1280,ih=720,slot=0;
    const int native_grid = w==iw && h==ih, implicit_downsample=0, temporal_inapplicable=0;
    unsigned raster_features=16|32,sampling=32;
    VkFormat sample_fmt=g_sfmt;
    spatial_image *output=&g_spatial.image[SP_OUTPUT],*intermediate=&g_spatial.image[SP_INTERMEDIATE];
    const char *reason=NULL;
    int disable_post=0,reclaimed_optional=0;
    int recovery_reserved=flow; // model an admitted temporal attempt at the allocation seam
select_spatial_bilinear:;
select_backend:;
    int raster=!flow&&mode!=SP_BILINEAR;
    int rcas=mode==SP_FSR1&&sharpness>0.001f&&ticket>=g_spatial.rcas_retry_after;
    int stage_needed=!flow;
    VkImageUsageFlags stage_usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|(raster?VK_IMAGE_USAGE_SAMPLED_BIT:VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    unsigned native_view=native_available;
'''+block+r'''
    last_mode=mode;sharpened=post||rcas;return output;
'''+cleanup+r'''
}
static void reset(unsigned budget) { memset(&g_spatial,0,sizeof g_spatial);cap=budget;failure_shared=shared_attempts=evictions=deferred=last_mode=sharpened=first_mandatory=first_optional=attempts=recovery_cancels=0; }
int main(void) {
    reset(100);
    assert(!(run(SP_BILINEAR,0,0,2560,98)->usage & VK_IMAGE_USAGE_SAMPLED_BIT));
    g_spatial.supersampling=1;
    assert(run(SP_BILINEAR,0,0,2560,99)->usage & VK_IMAGE_USAGE_SAMPLED_BIT);
    reset(100);g_spatial.supersampling=1;failure_shared=1;
    assert(!(run(SP_BILINEAR,0,0,2560,99)->usage & VK_IMAGE_USAGE_SAMPLED_BIT));
    assert(!(run(SP_BILINEAR,0,0,2560,230)->usage & VK_IMAGE_USAGE_SAMPLED_BIT));
    assert(shared_attempts==1 && last_mode==SP_BILINEAR);
    reset(85);
    assert(run(SP_BILINEAR,0,1,1920,100));
    assert(first_mandatory && first_optional>first_mandatory);
    assert(last_mode==SP_BILINEAR&&!sharpened);
    reset(65);
    g_spatial.image[SP_INTERMEDIATE]=(spatial_image){.texture={1,1920,1080,37},.usage=8,.view_fmt=37,.bytes=40,.last_use=1};
    assert(run(SP_BILINEAR,0,0,1920,100));
    assert(evictions==1 && g_spatial.report_alloc_waits==1 && last_mode==SP_BILINEAR);
    reset(100);failure_shared=1;
    assert(run(SP_BILINEAR,0,0,1920,100));
    assert(shared_attempts==1 && g_spatial.shared_output_retry.after==108);
    assert(run(SP_BILINEAR,0,0,1920,221));
    assert(shared_attempts==1); // do not reallocate a working narrow output
    assert(run(SP_BILINEAR,0,0,2560,222));
    assert(shared_attempts==2 && !g_spatial.shared_output_retry.after);
    reset(100);
    const int required_images[] = {SP_SOURCE, SP_OUTPUT};
    for (unsigned i = 0; i < sizeof required_images / sizeof required_images[0]; ++i) {
        busy_image=required_images[i];
        assert(!run(SP_BILINEAR,0,0,1920,100));
        assert(last_mode==SP_NATIVE && g_spatial.image_reclaim_pending);
        assert(!g_spatial.retry_after && !g_spatial.shared_output_retry.after);
        busy_image=-1;
        assert(run(SP_BILINEAR,0,0,1920,101));
        reset(100);
    }
    reset(60);
    assert(run(SP_SGSR2,1,1,1920,100));
    assert(last_mode==SP_SGSR2&&!sharpened&&!deferred);
    reset(60);direct_available=1;
    assert(run(SP_SGSR2,1,1,1920,100));
    assert(last_mode==SP_SGSR2&&sharpened&&!deferred&&!first_optional);
    direct_available=0;
    reset(60);native_available=1;
    assert(run(SP_BILINEAR,0,1,1920,100));
    assert(last_mode==SP_BILINEAR&&sharpened&&!first_optional);
    native_available=0;
    reset(85);
    assert(run(SP_FSR1,0,1,1920,100));
    assert(last_mode==SP_FSR1&&!sharpened);
    reset(0);
    assert(!run(SP_SGSR2,1,1,1920,100));
    assert(last_mode==SP_NATIVE && deferred==1 && recovery_cancels==1);
    reset(0);
    assert(!run(SP_BILINEAR,0,0,1920,100));
    assert(last_mode==SP_NATIVE && !recovery_cancels);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as d:
            d=Path(d);(d/'case.c').write_text(source)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT/'nxnative/dm/android'),str(d/'case.c'),'-o',str(d/'case')],check=True)
            subprocess.run([str(d/'case')],check=True)

if __name__=='__main__': unittest.main()
