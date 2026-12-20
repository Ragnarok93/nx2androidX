"""Cube requests reject incompatible backing images before the descriptor fallback."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def between(text, start, end):
    return text[text.index(start):text.index(end, text.index(start))]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class CubeViews(unittest.TestCase):
    def test_production_views_and_descriptor_fallback(self):
        tex = (ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        exe = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        header = (ROOT/'nxnative/dm/android/gfx_vk.h').read_text()
        code = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "nxnative/dm/android/gfx_vk_format_properties.h"
#include <stdint.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdatomic.h>
#include "nxnative/dm/android/gfx_vk_bc4_view_policy.h"
#include "nxnative/dm/android/gfx_vk_bc4_mask_policy.h"
#include "nxnative/dm/gfx/nvn/nvn_obj.h"
#include "nxnative/dm/android/gfx_vk_pool_handle.h"
#include "nxnative/dm/android/gfx_vk_view_ranges.h"
#include "nxnative/dm/android/gfx_vk_transfer_bounds.h"
#include "nxnative/dm/android/gfx_vk_view_usage.h"
#include "nxnative/dm/gfx/nvn/nvn_hmap.h"
#include "nxnative/dm/gfx/nvn/gfx_vk_resolution_ownership.h"
#define VKLOG(...) ((void)0)
static unsigned view_logs;
static int red_calls;
static char last_red[512];
static void capture_red(const char *fmt, ...) {
    if (!strncmp(fmt, "[RED] [vk] texture ", 19)) { view_logs++; return; }
    va_list ap; va_start(ap,fmt); vsnprintf(last_red,sizeof last_red,fmt,ap); va_end(ap); red_calls++;
}
#define LOG capture_red
'''
        code += next(line for line in header.splitlines() if line.startswith('#define VKRED_ONCE(')) + '\n'
        code += between(header, 'typedef struct { VkFormat vk;', 'const vkfmt_t *vk_fmt')
        code += between(header, 'static inline int vk_view_selects_stencil', 'void vk_bc_decode')
        code += between(header, 'typedef struct vkimg vkimg_t;', '// Replay thread, outside any render pass.')
        code += between(header, 'enum { RK_SUPPORT', '_Static_assert(sizeof(dmsv_bind)')
        code += r'''
static struct { VkDevice dev; VkPhysicalDevice pd; int radv_bc4_bc3_requested; } V;
static uint64_t g_wseq, g_tex_gen=1, g_set_epoch=1, g_x_logfs;
static int g_var_now, g_tracing, g_pd_state, g_pd_effects, g_pd_full, g_sub_pass;
static uint64_t g_pd_capture_id;
static struct { FILE *usage; int metadata_only; } g_sc;
static void tsnc_live_binding(const dmsv_bind *b,const VkDescriptorImageInfo *ii,const vkimg_t *im,const tex_t *t) {
    (void)b; (void)ii; (void)im; (void)t; abort();
}
/* This fixture exercises native views only. Unexpected scaled operations fail. */
static int vk_rs_tracking(void) { return 0; }
static void vk_rs_note(vkimg_t *im, uint32_t flags) { (void)im; (void)flags; abort(); }
static void *g_rs_collect;
static void resolution_note_binding(int st, const dmsv_bind *b, vkimg_t *im, int storage) { (void)st; (void)b; (void)im; (void)storage; abort(); }
static void resolution_collect_sample(int st, const dmsv_bind *b, vkimg_t *im, int storage) { (void)st; (void)b; (void)im; (void)storage; abort(); }
static void surface_descriptor(const vkimg_t *im, VkImageView view, int stage, int binding, unsigned element, int storage, VkComponentMapping swizzle) {
    (void)im; (void)view; (void)stage; (void)binding; (void)element; (void)storage; (void)swizzle;
    abort();
}
static int vk_tex_trace_alias(vkimg_t *im, uint64_t shader, unsigned stage, unsigned binding,
                               uint64_t submission, int pass, uint64_t capture, vkimg_t *producer) {
    (void)im; (void)shader; (void)stage; (void)binding; (void)submission; (void)pass; (void)capture; (void)producer;
    abort();
}
static void bc4_mask_invalidate(vkimg_t *im);
static void vk_tex_mark_bound(vkimg_t *im) { bc4_mask_invalidate(im); im->wseq = ++g_wseq; im->gpu_w = 1; }
static void vk_tex_mark_written(vkimg_t *im) { vk_tex_mark_bound(im); }
/* Native-only view fixture: experimental alias mode is disabled. */
static int vk_tex_plain_alias_enabled(void) { return 0; }
static void vk_tex_plain_alias_sample(vkimg_t *im) { (void)im; }
static void vk_tex_bc_alias_sample(vkimg_t *im) { (void)im; }
static int vk_tex_bc_alias_request_pair(vkimg_t *src,vkimg_t *dst) { (void)src; (void)dst; return 0; }
static void vk_tex_plain_alias_storage_hazard(vkimg_t *im) { (void)im; }
static int vk_tex_plain_alias_compute_base(vkimg_t *im) { (void)im; abort(); }
static void vk_tex_plain_alias_request(vkimg_t *im) { (void)im; abort(); }
static uint64_t g_guest_clear_revision;
static unsigned P_color_cleared,P_color_drawn;
static VkRenderingInfo P_ri;
static VkRenderingAttachmentInfo P_ca[8];
static struct {vkimg_t *im;} P_att[8];
/* No compressed aliases exist in this view fixture. Check the replay
 * publishes only after the compute producer has been marked written. */
static unsigned alias_publish_calls;
static VkCommandBuffer vk_cmd(void) { return (VkCommandBuffer)(uintptr_t)2; }
static void vk_tex_bc_alias_publish(VkCommandBuffer cb, vkimg_t *im) {
    assert(cb == vk_cmd() && im && im->gpu_w && im->wseq && !im->novl);
    alias_publish_calls++;
}
static void surface_alias_add(const char *role, const vkimg_t *im, VkImageView v, VkFormat fmt,
                              VkImageSubresourceRange range, int stage, int binding, uint64_t shader) {
    (void)role; (void)im; (void)v; (void)fmt; (void)range; (void)stage; (void)binding; (void)shader;
    abort();
}
static struct { struct { uint64_t key; unsigned world_r16; } *sh[6]; int pass_open; } S;
static vkimg_t image;
static tex_t texture;
static view_t subview;
static int has_subview, view_calls, dummy_calls, lookup_calls, sampler_calls;
static VkImageViewCreateInfo last_view;
static VkImageUsageFlags last_usage;
static VkImageView dummy;
static int dummy_dim, dummy_arr, dummy_ms, dummy_storage, dummy_int;
static vkfmt_t format = {.vk=VK_FORMAT_R8G8B8A8_UNORM, .kind=1, .bpb=4};
static const vkfmt_t *vk_fmt(int f) { (void)f; return &format; }
static int last_sampled_lookup;
static vkimg_t *vk_tex_get(const tex_t *t, int sampled) { (void)t; last_sampled_lookup=sampled; return &image; }
static void alias_check(vkimg_t *im,int sampled) { (void)im; (void)sampled; }
// gfx_vk.h declares this; vk_tex_view calls it before its definition
VkImageView vk_tex_view_as(const tex_t *t, const view_t *vw, int dim, int arrayed, int as_attachment, vkimg_t **img_out, VkFormat vfmt);
static void vk_watch(const vkimg_t *im, const char *s) { (void)im; (void)s; }
void vk_texdump_note(vkimg_t *im) { (void)im; }
static void vk_defer_free_view(VkImageView v) { (void)v; }
// These native-view tests can reuse a certified R8 companion but never stage
// new CPU texture bytes. Abort if a Vulkan upload escapes that boundary.
static _Atomic uint64_t g_bc4_mask_bytes;
static int vk_sub_open(void) { return 0; }
static uint64_t pkg_hash(const uint8_t *p,size_t n) {(void)p;(void)n;abort();}
static int nvn_deswizzle(const nvn_texdesc *d,unsigned lv,unsigned ly,const void *p,void *o,size_t pitch) {(void)d;(void)lv;(void)ly;(void)p;(void)o;(void)pitch;abort();}
static void *vk_scratch_try(VkDeviceSize n,VkDeviceSize a,VkBuffer *b,VkDeviceSize *o) {(void)n;(void)a;(void)b;(void)o;abort();}
static int nvn_bc_decode(int f,unsigned w,unsigned h,unsigned d,const void *s,size_t n,size_t r,size_t sl,void *o,size_t on,size_t orow,size_t osl) {(void)f;(void)w;(void)h;(void)d;(void)s;(void)n;(void)r;(void)sl;(void)o;(void)on;(void)orow;(void)osl;abort();}
static void vkGetImageMemoryRequirements(VkDevice d,VkImage i,VkMemoryRequirements *r) {(void)d;(void)i;(void)r;abort();}
static void bc4_mask_free_image(vkimg_t *d,VkImageView v) {(void)d;(void)v;abort();}
static void bc4_mask_drop(vkimg_t *im) {(void)im;abort();}
static VkCommandBuffer vk_upload_cmd(void) {abort();}
static void vk_tex_prepare(VkCommandBuffer cb,vkimg_t *im) {(void)cb;(void)im;abort();}
static void vkCmdCopyBufferToImage(VkCommandBuffer cb,VkBuffer b,VkImage i,VkImageLayout l,uint32_t n,const VkBufferImageCopy *p) {(void)cb;(void)b;(void)i;(void)l;(void)n;(void)p;abort();}
static void vk_img_barrier_all(VkCommandBuffer cb) {(void)cb;abort();}
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p, VkFormat f, VkFormatProperties *out) {
    (void)p; (void)f; *out=(VkFormatProperties){.optimalTilingFeatures=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT};
}
/* This fixture tests uncompressed native views. A BC4-specific capability
 * query here would be an unintended change in the native path. */
static VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties(
    VkPhysicalDevice pd, VkFormat format, VkImageType type, VkImageTiling tiling,
    VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *props) {
    (void)pd; (void)format; (void)type; (void)tiling; (void)usage; (void)flags; (void)props;
    abort();
}
static VkResult vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out) {
    (void)d; (void)a; last_view=*ci; last_usage=((const VkImageViewUsageCreateInfo *)ci->pNext)->usage; *out=(VkImageView)(uintptr_t)(++view_calls); return VK_SUCCESS;
}
static vkimg_t *vk_tex_by_id(int tid, const view_t **v, const tex_t **t) {
    (void)tid; ++lookup_calls; *t=&texture; *v=has_subview?&subview:NULL; return &image;
}
static uint64_t mtl_last_fence(void) { return 4; }
static int guest_filter_source(int st, const dmsv_bind *b, unsigned element, int storage) {
    (void)st; (void)b; (void)element; (void)storage; return 0;
}
static void guest_check_source(const vkimg_t *im, VkImageView view) {
    (void)im; (void)view; abort();
}
static VkSampler samp_for(int st, const dmsv_bind *b, uint64_t h, int n, unsigned element) {
    (void)st; (void)b; (void)h; (void)n; (void)element; ++sampler_calls; return (VkSampler)(uintptr_t)99;
}
static VkImageView vk_dummy_view(int dim, int arr, int ms, int storage, int is_int) {
    ++dummy_calls; dummy_dim=dim; dummy_arr=arr; dummy_ms=ms; dummy_storage=storage; dummy_int=is_int;
    return dummy;
}
static unsigned dummy_spv;
static VkImageView vk_dummy_storage_view(int dim,int arr,int ms,unsigned spv) {
    dummy_spv=spv;return vk_dummy_view(dim,arr,ms,1,spv>=30?1:2);
}
'''
        code += between(tex, 'static VkImageAspectFlags aspect_of(', '// ---------------- images')
        code += between(tex, 'static unsigned layers_of(', '// storage key:')
        code += between(tex, 'static VkFormat srgb_twin(', 'static vkimg_t *img_new_description(')
        # Execute the actual image setup through its saved creation flags; GPU
        # allocation/upload is outside this host-only compatibility regression.
        setup = between(tex, 'static vkimg_t *img_new_description(', '    VkResult r = vkCreateImage(')
        code += setup + '    (void)unbound; return im;\n}\n' + between(tex, 'static vkimg_t *img_new(', '// P1: allocate isolated physical variants.')
        code += between(tex, 'static void bc4_mask_invalidate(', 'void vk_tex_note_content_write(')
        code += between(tex, 'typedef struct vview', '// ---------------- texture / sampler ID tables')
        code += between(exe, 'enum { TVC =', 'static uint64_t g_num_um')
        code += between(exe, 'static int tex_desc_for(', '// Reuse within a submission')
        code += r'''
static void reset(int target, unsigned w, unsigned h, unsigned layers, unsigned samples) {
    vk_tex_view_drop_all(&image); memset(g_tvc,0,sizeof g_tvc); ++g_set_epoch;
    g_compute_image_count=0; g_compute_image_overflow=0;
    texture=(tex_t){.d={.target=target,.width=w,.height=h,.depth=layers,.levels=3,.samples=samples,.format=0x25}};
    vkimg_t *created=img_new(&texture,&format); image=*created; free(created);
    image.img=(VkImage)(uintptr_t)1; has_subview=0; view_calls=dummy_calls=lookup_calls=sampler_calls=0;
    dummy=(VkImageView)(uintptr_t)10000;
}
static void rejected(int arr) {
    int calls=view_calls; VkImageView v=vk_tex_view(&texture,has_subview?&subview:NULL,3,arr,0,NULL);
    if(v) fprintf(stderr,"cube rejection returned non-null type=%d layers=%u flags=%u\n",last_view.viewType,last_view.subresourceRange.layerCount,image.cflags);
    assert(!v); assert(view_calls==calls);
    dmsv_bind b={.dim=3,.flags=arr}; VkDescriptorImageInfo ii;
    assert(tex_desc_for(1,&b,1,&ii,0,0)==0);
    assert(ii.imageView==dummy && dummy_dim==3 && dummy_arr==arr && !dummy_ms && !dummy_storage && !dummy_int);
    assert(ii.sampler==(VkSampler)(uintptr_t)99 && ii.imageLayout==VK_IMAGE_LAYOUT_GENERAL);
    assert(dummy_calls==1 && view_calls==calls);
    // Rejection never caches the incompatible real view (or a dummy as real).
    tex_desc_for(1,&b,1,&ii,0,0); assert(dummy_calls==2 && lookup_calls==2 && view_calls==calls);
    tex_desc_for(1,&b,1,&ii,0,1); assert(ii.imageView==dummy && dummy_storage==1 && dummy_dim==3 && dummy_arr==arr);
}
static void accepted(int arr, unsigned base, unsigned count) {
    dmsv_bind b={.dim=3,.flags=arr}; VkDescriptorImageInfo ii;
    tex_desc_for(1,&b,1,&ii,0,0);
    assert(ii.imageView && ii.imageView!=dummy && !dummy_calls);
    assert(last_view.viewType==(arr?VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:VK_IMAGE_VIEW_TYPE_CUBE));
    assert(last_view.subresourceRange.baseArrayLayer==base && last_view.subresourceRange.layerCount==count);
    assert(last_view.image==image.img && (image.cflags&VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT));
    int calls=view_calls,lookups=lookup_calls; VkImageView saved=ii.imageView;
    tex_desc_for(1,&b,1,&ii,0,0); assert(ii.imageView==saved && view_calls==calls && lookup_calls==lookups);
    assert(vk_tex_view(&texture,has_subview?&subview:NULL,3,arr,0,NULL)==saved && view_calls==calls);
}
int main(int argc, char **argv) {
    (void)argv;
    if (argc>1) {
        reset(4,16,16,7,1); accepted(0,0,6);
        reset(4,16,16,8,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=2,.nlayers=6}; accepted(0,2,6);
        reset(4,16,16,14,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=2,.nlayers=12}; accepted(1,2,12);
        vk_tex_view_drop_all(&image); free(g_views.keys); free(g_views.vals); return 0;
    }
    for (int i=0;i<4;i++) {
        int array=i&1, layers=i==3?3:array?8:1;
        format=(vkfmt_t){.vk=VK_FORMAT_R16_UNORM,.kind=1,.bpb=2};
        int size=i==3?448:i==2?192:array?1024:96, st=i==3?5:array?0:1;
        reset(array?4:1,size,size,layers,1);
        texture.d.format=NVN_FORMAT_R16;
        texture.set_swz=1; texture.swz=2|(1<<9);
        assert(image.cflags&VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
        assert(!image.fixed_fmt || image.fmt2==VK_FORMAT_R8G8_UNORM);
        dmsv_bind map={.dim=1,.flags=array,.binding=array?1:3};
        VkDescriptorImageInfo desc;
        __typeof__(*S.sh[0]) shader={.world_r16=1u<<map.binding};
        S.sh[st]=&shader;
        assert(!tex_desc_for(st,&map,1,&desc,0,0));
        assert(last_view.format==VK_FORMAT_R8G8_UNORM && !image.gpu_w);
        assert(last_view.components.g==VK_COMPONENT_SWIZZLE_G && last_view.components.b==VK_COMPONENT_SWIZZLE_ONE);
        assert(last_view.subresourceRange.layerCount==(unsigned)layers);
        VkImageView filtered=desc.imageView;
        shader.world_r16=0;
        assert(!tex_desc_for(st,&map,1,&desc,0,0));
        assert(last_view.format==VK_FORMAT_R16_UNORM && filtered!=desc.imageView);
        shader.world_r16=1u<<map.binding;
        assert(!tex_desc_for(st,&map,1,&desc,0,0) && desc.imageView==filtered);
        S.sh[st]=NULL;
    }
    format=(vkfmt_t){.vk=VK_FORMAT_R8G8B8A8_UNORM,.kind=1,.bpb=4};
    reset(1,32,32,1,1);
    texture.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;
    image.usage |= VK_IMAGE_USAGE_STORAGE_BIT; // mock backing created with storage capability
    texture.set_swz=1; texture.swz=2|(3<<3)|(4<<6)|(1<<9); // sampled alpha one
    dmsv_bind float_image = {.dim=1};
    VkDescriptorImageInfo info;
    assert(tex_desc_for(0,&float_image,1,&info,0,0) == 0 && info.imageView && !image.gpu_w);
    assert(lookup_calls == 1);
    VkImageView sampled=info.imageView;
    assert(last_usage==VK_IMAGE_USAGE_SAMPLED_BIT && last_view.components.a==VK_COMPONENT_SWIZZLE_ONE);
    image.guest_clear_write = 7;
    assert(tex_desc_for(0,&float_image,1,&info,0,1) == 0 && info.imageView && image.gpu_w);
    assert(!image.guest_clear_write);
    assert(info.imageView!=sampled && last_usage==VK_IMAGE_USAGE_STORAGE_BIT);
    assert(last_view.components.r==0 && last_view.components.g==0 && last_view.components.b==0 && last_view.components.a==0);
    assert(lookup_calls == 2);
    image.guest_clear_write = 8;
    assert(tex_desc_for(0,&float_image,1,&info,0,1) == 0 && lookup_calls == 2);
    assert(!image.guest_clear_write);
    reset(1,32,32,1,1);
    texture.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;
    image.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    g_compute_image_count = 0;
    assert(tex_desc_for(5,&float_image,1,&info,0,1) == 0 && info.imageView);
    assert(g_compute_image_count == 1 && image.wseq == 0);
    compute_images_written();
    assert(image.gpu_w && image.wseq != 0 && alias_publish_calls == 1);
    uint64_t first_write = image.wseq;
    g_compute_image_count = 0;
    assert(tex_desc_for(5,&float_image,1,&info,0,1) == 0 && lookup_calls == 1);
    assert(g_compute_image_count == 1 && image.wseq == first_write);
    compute_images_written();
    assert(image.wseq > first_write && alias_publish_calls == 2);
    g_compute_image_count = sizeof g_compute_images / sizeof g_compute_images[0];
    image.guest_clear_write = 9;
    assert(tex_desc_for(5,&float_image,1,&info,0,1) == 0 && lookup_calls == 1);
    assert(!image.guest_clear_write);
    // Same byte size and numeric class do not imply the same storage format.
    // Mutable images can expose either declared format with identity swizzle.
    reset(1,32,32,1,1);
    image.fixed_fmt=0;
    image.cflags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    image.usage|=VK_IMAGE_USAGE_STORAGE_BIT;
    dmsv_bind rgba_uint={.dim=1,.fmt=32},r_uint={.dim=1,.fmt=33};
    assert(tex_desc_for(0,&rgba_uint,1,&info,0,1)==0 && info.imageView!=dummy);
    assert(last_view.format==VK_FORMAT_R8G8B8A8_UINT);
    VkImageView rgba_view=info.imageView;
    assert(tex_desc_for(0,&r_uint,1,&info,0,1)==0 && info.imageView!=dummy);
    assert(last_view.format==VK_FORMAT_R32_UINT && info.imageView!=rgba_view);
    int storage_calls=view_calls;
    assert(tex_desc_for(0,&rgba_uint,1,&info,0,1)==0 && info.imageView==rgba_view);
    assert(view_calls==storage_calls);
    assert(vk_storage_int_fmt(4,23)==VK_FORMAT_R8G8B8A8_SINT);
    assert(vk_storage_int_fmt(4,24)==VK_FORMAT_R32_SINT);
    assert(vk_storage_int_fmt(8,32)==VK_FORMAT_UNDEFINED);
    assert(vk_storage_int_fmt(4,0)==VK_FORMAT_UNDEFINED);
    // A format-listed backing cannot silently replace a requested R32ui
    // view with RGBA8 UNORM. Use the exact-format fallback, not a real
    // image falsely marked as a storage destination.
    reset(1,32,32,1,1);
    image.fixed_fmt=1;image.fmt_cls[0]=image.fmt_cls[1]=0;
    image.usage|=VK_IMAGE_USAGE_STORAGE_BIT;
    assert(tex_desc_for(0,&r_uint,1,&info,0,1)==0);
    assert(info.imageView==dummy&&dummy_spv==33&&!image.gpu_w);
    assert(!view_calls); // reject before creating a wrong-format Vulkan view
    // Native integer backings must also match the declared component layout.
    format.vk=VK_FORMAT_R8G8B8A8_UINT;format.is_int=1;
    reset(1,32,32,1,1);
    image.fixed_fmt=1;image.fmt_cls[0]=image.fmt_cls[1]=0;
    image.usage|=VK_IMAGE_USAGE_STORAGE_BIT;
    tex_desc_for(0,&rgba_uint,1,&info,0,1);
    assert(info.imageView!=dummy&&last_view.format==VK_FORMAT_R8G8B8A8_UINT&&last_sampled_lookup);
    int native_views=view_calls;
    tex_desc_for(0,&r_uint,1,&info,0,1);
    assert(info.imageView==dummy&&dummy_spv==33&&view_calls==native_views);
    image.fixed_fmt=0;
    image.cflags&=~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    tex_desc_for(0,&r_uint,1,&info,0,1);
    assert(info.imageView==dummy&&view_calls==native_views);
    image.cflags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    tex_desc_for(0,&r_uint,1,&info,0,1);
    assert(info.imageView!=dummy&&last_view.format==VK_FORMAT_R32_UINT&&!last_sampled_lookup);
    format.vk=VK_FORMAT_R8G8B8A8_UNORM;format.is_int=0;
    assert(tex_desc_for(0,&rgba_uint,0,&info,0,1)==0);
    assert(info.imageView==dummy&&dummy_spv==32);
    // Dynamic float arrays resolve each registration once on miss, zero
    // times on a valid cached hit; no sampler lookup is needed.
    reset(1,32,32,1,1);
    dmsv_bind separate={.kind=RK_TEXD,.dim=1};
    assert(tex_desc_for(1,&separate,1,&info,0,0)==0);
    assert(info.imageView && info.imageView!=dummy && !info.sampler && !sampler_calls && lookup_calls==1);
    VkImageView first=info.imageView;
    assert(tex_desc_for(1,&separate,1,&info,1,0)==0);
    assert(info.imageView==first && !info.sampler && !sampler_calls && lookup_calls==1);
    // A regular integer view in the cache cannot bypass float-only admission.
    reset(1,32,32,1,1); format.is_int=1;
    assert(tex_desc_for(1,&float_image,1,&info,0,0)==1 && info.imageView!=dummy);
    assert(tex_desc_for(1,&separate,1,&info,0,0)==0 && info.imageView==dummy && !dummy_int && !info.sampler);
    assert(lookup_calls==2 && sampler_calls==1);
    format.is_int=0;
    // The reported failure: an ordinary 2D view already exists in the cache.
    reset(1,16,16,1,1); assert(vk_tex_view(&texture,NULL,1,0,0,NULL)); rejected(0);
    assert(red_calls==1 && strstr(last_red,"[RED]") && strstr(last_red,"image 16x16x1") && strstr(last_red,"layers 1") && strstr(last_red,"cflags 0x"));
    assert(strstr(last_red,"levels 0+3") && strstr(last_red,"range 0+1"));
    reset(4,16,16,5,1); rejected(1);
    format.is_int=1;format.is_sint=1;
    reset(1,32,32,1,1);
    dmsv_bind signed_cube={.dim=3};
    assert(tex_desc_for(1,&signed_cube,1,&info,0,0)==2);
    assert(info.imageView==dummy&&dummy_int==2);
    format.is_sint=0;
    assert(tex_desc_for(1,&signed_cube,1,&info,0,0)==1);
    assert(info.imageView==dummy&&dummy_int==1);
    format.is_int=0;
    // Valid 2D-array storage with six layers must also have the creation flag.
    reset(4,16,8,6,1); rejected(0);
    reset(4,16,16,6,4); rejected(1);
    reset(4,16,16,7,1); rejected(1); // cube-array ranges still require six-face groups
    reset(3,16,6,1,1); rejected(0); // 1D-array, six layers
    reset(2,16,16,6,1); rejected(0); // 3D depth does not supply cube faces
    reset(4,16,16,12,1); image.cflags&=~VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT; rejected(1);
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=6,.nlayers=5}; rejected(0);
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=7,.nlayers=6}; rejected(1);
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=0,.nlayers=7}; rejected(1);
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=12,.nlayers=6}; rejected(0);
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=UINT16_MAX,.nlayers=UINT16_MAX}; rejected(1);
    reset(8,16,16,1,1); accepted(0,0,6);
    reset(9,16,16,12,1); accepted(1,0,12);
    reset(4,16,16,12,1); accepted(0,0,6);
    reset(4,16,16,12,1); accepted(1,0,12);
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=6,.nlayers=6,.set_levels=1,.base_level=1,.nlevels=1}; accepted(0,6,6);
    assert(last_view.subresourceRange.baseMipLevel==1 && last_view.subresourceRange.levelCount==1);
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=6,.nlayers=0}; accepted(1,6,6);
    // Cube faces are six consecutive layers; base layer need not be a multiple of six.
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=1,.nlayers=6}; accepted(1,1,6);
    // Single-cube requests take six faces from a larger selected range.
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_layers=1,.min_layer=1,.nlayers=7}; accepted(0,1,6);
    // A conflicting NVN view target cannot undo the shader's cube type once
    // the backing image and selected range are known to support it.
    reset(4,16,16,12,1); has_subview=1; subview=(view_t){.set_target=1,.target=3}; accepted(0,0,6);
    // Sample count is part of descriptor identity, including cached hits.
    reset(1,16,16,1,1);
    dmsv_bind ms_image={.dim=1,.flags=2};
    assert(tex_desc_for(1,&float_image,1,&info,0,0)==0&&info.imageView!=dummy);
    VkImageView single=info.imageView;
    assert(tex_desc_for(1,&ms_image,1,&info,0,0)==0&&info.imageView==dummy&&dummy_ms);
    assert(view_calls==1&&lookup_calls==2);
    assert(tex_desc_for(1,&float_image,1,&info,0,0)==0&&info.imageView==single&&lookup_calls==2);
    assert(tex_desc_for(1,&ms_image,1,&info,0,1)==0&&info.imageView==dummy&&dummy_ms&&dummy_storage);
    assert(!image.gpu_w&&view_calls==1);
    reset(1,16,16,1,4);
    assert(tex_desc_for(1,&ms_image,1,&info,0,0)==0&&info.imageView!=dummy);
    VkImageView multi=info.imageView;
    assert(tex_desc_for(1,&float_image,1,&info,0,0)==0&&info.imageView==dummy&&!dummy_ms);
    assert(view_calls==1&&lookup_calls==2);
    assert(tex_desc_for(1,&ms_image,1,&info,0,0)==0&&info.imageView==multi&&lookup_calls==2);
    // A resolved backing whose sample count disagrees with registration
    // must not become a cached or write-tracked storage descriptor.
    reset(1,16,16,1,1);image.samples=4;image.usage|=VK_IMAGE_USAGE_STORAGE_BIT;
    assert(tex_desc_for(5,&float_image,1,&info,0,1)==0&&info.imageView==dummy);
    assert(!g_compute_image_count&&!image.gpu_w);
    // A cached ordinary view must never satisfy an incompatible shader.
    reset(1,16,16,1,1);
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL));
    dmsv_bind volume={.dim=2};
    int previous_views=view_calls;
    uint64_t previous_mismatches=vk_view_dim_mismatches();
    unsigned previous_logs=view_logs;
    assert(tex_desc_for(1,&volume,1,&info,0,0)==0);
    assert(info.imageView==dummy&&dummy_dim==2&&view_calls==previous_views);
    assert(tex_desc_for(1,&volume,1,&info,0,1)==0);
    assert(info.imageView==dummy&&dummy_dim==2&&dummy_storage&&view_calls==previous_views);
    assert(!vk_tex_view(&texture,NULL,0,0,0,NULL));
    // Depth one does not make a Vulkan 3D allocation into a 2D image.
    reset(2,16,16,1,1);
    subview=(view_t){.set_target=1,.target=1};
    assert(vk_tex_view(&texture,&subview,2,0,0,NULL));
    assert(last_view.viewType==VK_IMAGE_VIEW_TYPE_3D);
    previous_views=view_calls;
    assert(!vk_tex_view(&texture,&subview,1,0,0,NULL)&&view_calls==previous_views);
    assert(!vk_tex_view(&texture,NULL,1,1,0,NULL)&&view_calls==previous_views);
    assert(vk_view_dim_mismatches()==previous_mismatches+5);
    assert(view_logs==previous_logs+4);
    // The sampled/storage restriction does not disable valid slice attachments.
    assert(vk_tex_view(&texture,NULL,0xff,0,1,NULL));
    assert(last_view.viewType==VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    reset(3,16,6,1,1);
    assert(vk_tex_view(&texture,&subview,0,0,0,NULL));
    assert(last_view.viewType==VK_IMAGE_VIEW_TYPE_1D);
    assert(!vk_tex_view(&texture,NULL,1,0,0,NULL));
    // Reading a cube face as 2D and rendering into one remain valid.
    reset(8,16,16,1,1); subview=(view_t){.set_layers=1,.min_layer=2,.nlayers=1};
    assert(vk_tex_view(&texture,&subview,1,0,0,NULL)); assert(last_view.viewType==VK_IMAGE_VIEW_TYPE_2D && last_view.subresourceRange.baseArrayLayer==2);
    assert(vk_tex_view(&texture,&subview,3,0,1,NULL)); assert(last_view.viewType==VK_IMAGE_VIEW_TYPE_2D && last_view.subresourceRange.layerCount==1);
    reset(4,16,16,1,1);
    format = (vkfmt_t){.vk=VK_FORMAT_D24_UNORM_S8_UINT, .depth=1, .stencil=1};
    image.fmt = format.vk;
    image.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    texture.stencil = 1;
    assert(view_num(&texture, NULL) == 1);
    subview = (view_t){.set_dsmode=1, .dsmode=NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH};
    assert(view_num(&texture, &subview) == 0);
    assert(vk_tex_view(&texture, &subview, 1, 0, 0, NULL));
    assert(last_view.subresourceRange.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(vk_view_range.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(vk_tex_view(&texture, NULL, 1, 0, 0, NULL));
    assert(last_view.subresourceRange.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT);
    // Cache hit must hand the sampler the original view range as well.
    assert(vk_tex_view(&texture, &subview, 1, 0, 0, NULL));
    assert(vk_view_range.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
    texture.stencil = 0;
    subview.dsmode = NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL;
    assert(view_num(&texture, &subview) == 1);
    assert(vk_tex_view(&texture, &subview, 1, 0, 0, NULL));
    assert(vk_view_range.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT);
    assert(red_calls==1); // the production VKRED_ONCE keeps repeated refusals quiet
    format=(vkfmt_t){.vk=VK_FORMAT_R8G8B8A8_UNORM,.kind=1,.bpb=4};
    reset(1,64,64,1,1);
    V.radv_bc4_bc3_requested=1;
    format=(vkfmt_t){.vk=VK_FORMAT_BC4_UNORM_BLOCK,.kind=1,.compressed=1,.bw=4,.bh=4,.bpb=8};
    texture.d.format=image.nvn_format=0x49;
    texture.d.levels=image.levels=1;
    texture.set_swz=1;texture.swz=1|(1<<3)|(1<<6)|(2<<9);
    uint8_t mask_storage[2048]={0};texture.mem=mask_storage;texture.L.size=sizeof mask_storage;
    image.fmt=format.vk;image.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
    image.packaged=1;image.pkg_mem=mask_storage;image.pkg_span=mask_storage;image.pkg_len=sizeof mask_storage;
    image.content_seq=image.pkg_complete_seq=image.bc4_mask_seq=7;
    vkimg_t companion={0};image.bc4_mask=&companion;image.bc4_mask_view=(VkImageView)(uintptr_t)999;
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL)==image.bc4_mask_view && vk_view_fmt==VK_FORMAT_R8_UNORM);
    uint64_t old_gen=g_tex_gen;vk_tex_mark_bound(&image);
    assert(!image.bc4_mask_seq && g_tex_gen==old_gen+1);
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL)!=image.bc4_mask_view && vk_view_fmt==VK_FORMAT_BC4_UNORM_BLOCK);
    // A certified six-level noise view preserves its entire mip range.
    format=(vkfmt_t){.vk=VK_FORMAT_R8G8B8A8_UNORM,.kind=1,.bpb=4};
    reset(1,32,32,1,1);
    format=(vkfmt_t){.vk=VK_FORMAT_BC4_UNORM_BLOCK,.kind=1,.compressed=1,.bw=4,.bh=4,.bpb=8};
    texture.d.format=image.nvn_format=0x49;
    texture.d.levels=image.levels=6;
    texture.set_swz=1;texture.swz=2|(2<<3)|(2<<6)|(1<<9);
    uint8_t noise_storage[3072]={0};texture.mem=noise_storage;texture.L.size=sizeof noise_storage;
    image.fmt=format.vk;image.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
    image.packaged=1;image.pkg_mem=noise_storage;image.pkg_span=noise_storage;image.pkg_len=sizeof noise_storage;
    image.content_seq=image.pkg_complete_seq=image.bc4_mask_seq=8;
    image.bc4_mask=&companion;image.bc4_mask_view=(VkImageView)(uintptr_t)998;
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL)==image.bc4_mask_view && vk_view_fmt==VK_FORMAT_R8_UNORM);
    assert(vk_view_range.levelCount==6);
    // Deferred lighting uses the same mapping on longer chains.
    static uint8_t lighting[701440];
    texture.mem=lighting;image.pkg_mem=lighting;image.pkg_span=lighting;
    texture.L.size=image.pkg_len=sizeof lighting;
    image.w=image.h=texture.d.width=texture.d.height=1024;
    texture.d.levels=image.levels=11;
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL)==image.bc4_mask_view);
    assert(vk_view_fmt==VK_FORMAT_R8_UNORM && vk_view_range.levelCount==11);
    view_t partial_light={.set_levels=1,.base_level=1,.nlevels=10};
    assert(vk_tex_view(&texture,&partial_light,1,0,0,NULL)!=image.bc4_mask_view);
    assert(vk_view_fmt==VK_FORMAT_BC4_UNORM_BLOCK && vk_view_range.levelCount==10);
    image.w=image.h=texture.d.width=texture.d.height=64;
    texture.L.size=image.pkg_len=5120;
    texture.d.levels=image.levels=7;
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL)==image.bc4_mask_view);
    assert(vk_view_fmt==VK_FORMAT_R8_UNORM && vk_view_range.levelCount==7);
    vk_tex_mark_bound(&image);
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL)!=image.bc4_mask_view);
    assert(vk_view_fmt==VK_FORMAT_BC4_UNORM_BLOCK);
    // BC5 uses green for alpha, and must keep both decoded components.
    format=(vkfmt_t){.vk=VK_FORMAT_R8G8B8A8_UNORM,.kind=1,.bpb=4};
    reset(1,64,64,1,1);
    format=(vkfmt_t){.vk=VK_FORMAT_BC5_UNORM_BLOCK,.kind=1,.compressed=1,.bw=4,.bh=4,.bpb=16};
    texture.d.format=image.nvn_format=0x4b;
    texture.d.flags|=NVN_TEXTURE_FLAGS_IMAGE; // creation intent alone is not a GPU write
    texture.d.levels=image.levels=1;
    texture.set_swz=1;texture.swz=2|(2<<3)|(2<<6)|(3<<9);
    uint8_t dual_storage[4096]={0};texture.mem=dual_storage;texture.L.size=sizeof dual_storage;
    image.fmt=format.vk;image.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    image.packaged=1;image.pkg_mem=dual_storage;image.pkg_span=dual_storage;image.pkg_len=sizeof dual_storage;
    image.content_seq=image.pkg_complete_seq=image.bc4_mask_seq=9;
    image.bc4_mask=&companion;image.bc4_mask_view=(VkImageView)(uintptr_t)997;
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL)==image.bc4_mask_view && vk_view_fmt==VK_FORMAT_R8G8_UNORM);
    assert(vk_view_swizzle.a==VK_COMPONENT_SWIZZLE_G);
    vk_tex_mark_bound(&image);
    assert(vk_tex_view(&texture,NULL,1,0,0,NULL)!=image.bc4_mask_view);
    vk_tex_view_drop_all(&image); free(g_views.keys); free(g_views.vals);
}
'''
        with tempfile.TemporaryDirectory() as folder:
            src=Path(folder)/'cube.c';src.write_text(code);binary=Path(folder)/'cube'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-misleading-indentation','-I',str(ROOT),'-I',str(ROOT/'nxnative/dm/gfx/nvn/include'),'-I',str(ROOT/'nxnative/dm/third_party/vulkan-headers/include'),str(src),'-o',str(binary),'-pthread'],check=True)
            for mode in ([], ['non-multiple-layers']):
                with self.subTest(mode=mode):
                    result=subprocess.run([str(binary), *mode],capture_output=True,text=True)
                    self.assertEqual(result.returncode,0,result.stderr)


if __name__ == '__main__':
    unittest.main()
