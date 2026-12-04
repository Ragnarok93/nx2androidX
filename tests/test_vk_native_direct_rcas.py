"""Native RCAS must bypass the intermediate only on a certified direct path."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class NativeDirectRCAS(unittest.TestCase):
    def test_native_direct_skips_intermediate_without_changing_temporal_policy(self):
        source = (ROOT/'gfx_vk_spatial.h').read_text()
        a = source.index('    int direct_post =')
        b = source.index('    int raster_output =', a)
        decision = source[a:b]
        code = r'''
#include <assert.h>
static int available;
static int spatial_flow_rcas_ready(unsigned slot) { assert(!slot);return available; }
static int run(int post,int flow,int native_direct) {
    unsigned slot=0;(void)native_direct;
'''+decision+r'''
    return direct_post;
}
int main(void) {
    assert(run(1,0,1));
    assert(!run(1,0,0));
    assert(!run(0,0,0));
    assert(!run(1,1,0));
    available=1;assert(run(1,1,0));
    assert(!run(0,1,0));
    return 0;
}
'''
        self.compile_run(code)

    def test_native_view_certification_and_fallback(self):
        source = (ROOT/'gfx_vk_spatial.h').read_text()
        a = source.index('static VkImageView spatial_native_sample_view(')
        b = source.index('\n#endif', a)
        helper = source[a:b]
        a = source.index('    VkImageView native_view = VK_NULL_HANDLE;')
        b = source.index('    int wants_post =', a)
        gate = source[a:b]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#define VK_NULL_HANDLE 0
#define VK_SUCCESS 0
#define VK_FORMAT_R8G8B8A8_UNORM 37
#define VK_FORMAT_B8G8R8A8_UNORM 44
#define VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT 1
#define VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT 2
#define VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT 4
#define VK_IMAGE_USAGE_SAMPLED_BIT 8
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_VIEW_TYPE_2D 1
#define VK_IMAGE_LAYOUT_GENERAL 1
#define VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO 1
#define VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO 2
#define VK_COMPONENT_SWIZZLE_IDENTITY 0
#define SP_BILINEAR 1
#define SP_RCAS 2
typedef unsigned VkImageView,VkFormat,VkFormatFeatureFlags,VkDescriptorSet;
typedef struct { int s; void *next; unsigned pool,n; unsigned *layout; } VkDescriptorSetAllocateInfo;
typedef struct { int s; void *next; unsigned flags,img,type,fmt;
    struct { unsigned r,g,b,a; } components;
    struct { unsigned aspect,mip,levels,layer,layers; } range; } VkImageViewCreateInfo;
typedef struct { unsigned image,view,format,aspect,layout,logical_w,logical_h,physical_w,physical_h; } vk_rs_variant;
typedef struct { unsigned img,fmt,aspect,layout,w,h,d,layers,levels,samples,usage,vtype; vk_rs_variant *present_backing; } vkimg_t;
static struct { unsigned dev; } V;
static unsigned g_sfmt=37;
static struct { unsigned direct_set[8],pool,dsl; uint64_t rcas_retry_after; } g_spatial;
static unsigned descriptor_attempts,view_attempts,descriptor_fail,view_fail;
static int vkAllocateDescriptorSets(unsigned dev,const VkDescriptorSetAllocateInfo *a,VkDescriptorSet *set) {
    (void)dev;assert(a->n==1&&a->layout==&g_spatial.dsl);++descriptor_attempts;
    if(descriptor_fail)return -1;
    *set=100;return VK_SUCCESS;
}
static int vkCreateImageView(unsigned dev,const VkImageViewCreateInfo *a,void *allocator,VkImageView *view) {
    (void)dev;(void)allocator;assert(a->img==10&&a->type==1&&a->fmt==37&&a->range.aspect==1&&a->range.levels==1&&a->range.layers==1);
    ++view_attempts;if(view_fail)return -1;
    *view=123;return VK_SUCCESS;
}
static int spatial_pipeline_ready(int pass) { assert(pass==SP_RCAS);return 1; }
'''+helper+r'''
static VkImageView choose(vkimg_t *src,int native_grid,int physical,int isolated,int flip_y,float sharpness,int flow,int disable_post) {
    unsigned mode=SP_BILINEAR,slot=0,sample_fmt=37,src_features=3,raster_features=7,sampling=3;
    uint64_t ticket=100;
    (void)src;(void)native_grid;(void)physical;(void)isolated;(void)flip_y;(void)sharpness;
    (void)flow;(void)disable_post;(void)mode;(void)slot;(void)sample_fmt;(void)src_features;
    (void)raster_features;(void)sampling;(void)ticket;(void)spatial_pipeline_ready;
'''+gate+r'''
    return native_view;
}
int main(void) {
    vk_rs_variant v={.image=10,.format=37,.aspect=1,.layout=1,.logical_w=1920,.logical_h=1080,.physical_w=1920,.physical_h=1080};
    vkimg_t src={.img=10,.fmt=37,.aspect=1,.layout=1,.w=1920,.h=1080,.d=1,.layers=1,.levels=1,.samples=1,.usage=8,.vtype=1,.present_backing=&v};
    assert(!choose(&src,0,0,0,0,1,0,0));
    assert(!choose(&src,1,1,0,0,1,0,0));
    assert(!choose(&src,1,0,1,0,1,0,0));
    assert(!choose(&src,1,0,0,1,1,0,0));
    assert(!choose(&src,1,0,0,0,0,0,0));
    assert(!choose(&src,1,0,0,0,1,1,0));
    assert(!choose(&src,1,0,0,0,1,0,1));
    g_spatial.rcas_retry_after=101;
    assert(!choose(&src,1,0,0,0,1,0,0));g_spatial.rcas_retry_after=0;
    assert(!descriptor_attempts&&!view_attempts);
    src.vtype=2;assert(!spatial_native_sample_view(&src,37,3,0));src.vtype=1;
    src.usage=0;assert(!spatial_native_sample_view(&src,37,3,0));src.usage=8;
    src.samples=2;assert(!spatial_native_sample_view(&src,37,3,0));src.samples=1;
    src.fmt=43;assert(!spatial_native_sample_view(&src,37,3,0));src.fmt=37;
    v.image=11;assert(!spatial_native_sample_view(&src,37,3,0));v.image=10;
    v.physical_w=1280;assert(!spatial_native_sample_view(&src,37,3,0));v.physical_w=1920;
    assert(!spatial_native_sample_view(&src,37,1,0));
    assert(!descriptor_attempts&&!view_attempts);
    descriptor_fail=1;assert(!choose(&src,1,0,0,0,1,0,0));
    assert(descriptor_attempts==1&&!view_attempts&&!v.view);
    descriptor_fail=0;view_fail=1;assert(!choose(&src,1,0,0,0,1,0,0));
    assert(descriptor_attempts==2&&view_attempts==1&&!v.view);
    view_fail=0;assert(choose(&src,1,0,0,0,1,0,0)==123);
    assert(choose(&src,1,0,0,0,.5f,0,0)==123);
    assert(descriptor_attempts==2&&view_attempts==2&&v.view==123);
    assert(spatial_native_sample_view(&src,37,3,1)==123);
    assert(descriptor_attempts==3&&view_attempts==2);
    return 0;
}
'''
        self.compile_run(code)
        self.compile_run(code, ("-DSPATIAL_HOST_PROBE", "-DNATIVE_RCAS_HOST_PROBE"))

    def compile_run(self, code, defines=()):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c';src.write_text(code);exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            *defines,'-I',str(ROOT),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
