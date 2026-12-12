#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "nxnative/dm/android/gfx_vk_format_properties.h"
#include "nxnative/dm/android/gfx_vk_transfer_bounds.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nxnative/dm/gfx/nvn/nvn_obj.h"
#include "nvn_clear_color.h"
#include "gfx_vk_resolution_draw.h"
/* TYPES */
#define VKCHK(x) assert((x)==VK_SUCCESS)
static int red_calls;
static int fail_alloc, dedicated, direct_allocs, pool_calls, pooled_retired, direct_retired, destroyed;
static VkDeviceSize bound_offset;
static int slot_cookie, create_calls, fail_n;
#define VKRED_ONCE(...) ((void)red_calls++)
static struct { VkDevice dev; VkPhysicalDevice pd; } V;
static uint64_t g_tex_frame, g_guest_clear_revision;
uint64_t g_tex_gen=1; // real write provenance invalidates cached BC4 mask views
typedef struct {int fresh;uint64_t down_cap;} dm_fg_pressure_report;
static dm_fg_pressure_report pressure;
static uint64_t done_fence, executed_fence, last_fence;
static unsigned freed_memories;
static dm_fg_pressure_report vk_fg_pressure_snapshot(void){return pressure;}
static uint64_t vk_fence_done(void){return done_fence;}
static uint64_t vk_gpu_execution_done(void){return executed_fence;}
static uint64_t mtl_last_fence(void){return last_fence;}
enum { VK_CONTENT_GPU = 1, VK_CONTENT_CPU = 2 };
/* Alias-copy service is out of scope: these cases use non-alias images. */
static int alias_sync_fail,alias_sync_calls;
static int vk_tex_plain_alias_sync(VkCommandBuffer cb, vkimg_t *im) {(void)cb; assert(im && !im->plain_alias_layout.bpb);return ++alias_sync_calls!=alias_sync_fail;}
static int alias_base_ok,alias_base_calls;
static int vk_tex_plain_alias_compute_base(vkimg_t *im) {assert(im&&im->plain_alias_layout.bpb);++alias_base_calls;return alias_base_ok;}
static int vk_buf_at(uint64_t addr, uint64_t n, VkBuffer *b, VkDeviceSize *off) {(void)addr;(void)n;(void)b;(void)off;abort();}
static tex_t src, dst;
static vkimg_t images[16];
static int nimages, copies, blits, resolves, retired, barriers, same_image, reused_barriers,chain_barriers;
static unsigned char initial_transition[16];
static VkImageCopy last_copy, last_stencil_copy, last_copy_regions[16];
static uint32_t last_copy_region_count, dst_layer_mask;
static VkImageResolve last_resolve;
static VkImageBlit last_blit;
static VkFilter last_filter;
static VkClearColorValue last_clear;
static unsigned scoped_calls,scoped_mask,native_clears,depth_scoped,depth_native;static int scoped_fail;
static VkClearDepthStencilValue depth_value;
static VkRect2D scoped_rect;static VkImageSubresourceRange scoped_range;
static VkImage last_copy_src, last_copy_dst, last_resolve_src, last_resolve_dst;
static VkFormat blit_src_fmt, blit_dst_fmt;
static vkimg_t *by_handle(VkImage h) { uintptr_t n=(uintptr_t)h; assert(n>0 && n<=(uintptr_t)nimages); return &images[n-1]; }
static const vkfmt_t *vk_fmt(int n) {
    static const vkfmt_t f[]={{.vk=VK_FORMAT_R8G8B8A8_UNORM},{.vk=VK_FORMAT_R8G8B8A8_SRGB}, {.vk=VK_FORMAT_B8G8R8A8_UNORM},{.vk=VK_FORMAT_B8G8R8A8_SRGB},{.vk=VK_FORMAT_D32_SFLOAT},{.vk=VK_FORMAT_D16_UNORM}, {.vk=VK_FORMAT_D32_SFLOAT_S8_UINT}};
    static const vkfmt_t bc={.vk=VK_FORMAT_BC3_UNORM_BLOCK,.compressed=1,.bw=4,.bh=4,.bpb=16};
    static const vkfmt_t decoded={.vk=VK_FORMAT_R8G8B8A8_UNORM,.compressed=1,.bw=4,.bh=4,.bpb=16,.dec=4,.dbpp=4};
    static const vkfmt_t astc={.vk=VK_FORMAT_ASTC_5x4_UNORM_BLOCK,.compressed=1,.bw=5,.bh=4,.bpb=16};
    static const vkfmt_t uint8={.vk=VK_FORMAT_R8G8B8A8_UINT,.is_int=1};
    static const vkfmt_t sint8={.vk=VK_FORMAT_R8G8B8A8_SINT,.is_int=1,.is_sint=1};
    static const vkfmt_t uint16={.vk=VK_FORMAT_R16G16B16A16_UINT,.is_int=1};
    static const vkfmt_t r8={.vk=VK_FORMAT_R8_UNORM},rg8={.vk=VK_FORMAT_R8G8_UNORM};
    switch(n) {
    case NVN_FORMAT_R8:return &r8;
    case NVN_FORMAT_RG8:return &rg8;
    case NVN_FORMAT_RGBA8UI:return &uint8;
    case NVN_FORMAT_RGBA8I:return &sint8;
    case NVN_FORMAT_RGBA16UI:return &uint16;
    case NVN_FORMAT_RGBA_DXT5:return images[0].fmt==VK_FORMAT_R8G8B8A8_UNORM?&decoded:&bc;
    case NVN_FORMAT_RGBA_ASTC_5x4:return &astc;
    case NVN_FORMAT_RGBA8: case NVN_FORMAT_RGBX8:return &f[0];
    case NVN_FORMAT_RGBA8_SRGB:case NVN_FORMAT_RGBX8_SRGB:return &f[1];
    case NVN_FORMAT_BGRA8:case NVN_FORMAT_BGRX8:return &f[2];
    case NVN_FORMAT_BGRA8_SRGB:case NVN_FORMAT_BGRX8_SRGB:return &f[3];
    case NVN_FORMAT_DEPTH32F:return &f[4];
    case NVN_FORMAT_DEPTH16:return &f[5];
    case NVN_FORMAT_DEPTH24_STENCIL8: {
        static const vkfmt_t native_d24={.vk=VK_FORMAT_D24_UNORM_S8_UINT};
        return images[0].fmt==VK_FORMAT_D24_UNORM_S8_UINT ? &native_d24 : &f[6];
    }
    case 0x36: case 0x31: return &f[6];
    default:abort();
    }
}
static int g_rs_replay,scaled_active,scaled_lookups;
static vk_rs_variant physical;
static const uint8_t *g_rs_scope_end;
static unsigned offered;
void vk_present_offer_physical(const vkimg_t *source, const vkimg_t *display) {
    assert(source == &images[0] && display == &images[1] && display->gpu_w);
    offered++;
}
static vkimg_t *vk_tex(const tex_t *t) {
    assert(!scaled_active || t!=&src); // direct copy must not request native source
    return &images[same_image || t==&src?0:1];
}
static int vk_rs_cache_has_scaled(void) { return scaled_active; }
static int vk_rs_preflight_view(const tex_t *t,const view_t *v,int supported,nx_rs_draw_extent *extent) {
    assert(scaled_active && !v);assert(supported==(t==&src));
    *extent=(nx_rs_draw_extent){t->d.width,t->d.height,t==&src?physical.physical_w:t->d.width,t==&src?physical.physical_h:t->d.height,1};
    return t==&src?1:0;
}
static vkimg_t *vk_rs_copy_source(const tex_t *t) {
    assert(scaled_active && t==&src);scaled_lookups++;return &images[0];
}
static vkimg_t *vk_rs_native_for_full_clear(const p_clear_tex *c) { (void)c; abort(); }
static unsigned ended_passes;
static void vk_end_pass(void) {++ended_passes;}
static void vk_watch(const vkimg_t *im,const char *why) {(void)im;(void)why;}
static VkCommandBuffer vk_cmd(void) {return (VkCommandBuffer)(uintptr_t)1;}
static void vk_tex_prepare(VkCommandBuffer cb,vkimg_t *im) {(void)cb;(void)im;}
static void vk_img_barrier_all(VkCommandBuffer cb) {(void)cb;barriers++;}
static uint32_t vk_mem_type(uint32_t bits,VkMemoryPropertyFlags want,VkMemoryPropertyFlags avoid) {(void)bits;(void)want;(void)avoid;return 0;}
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p,VkFormat f,VkFormatProperties *o) {
    (void)p;(void)f;*o=(VkFormatProperties){.optimalTilingFeatures=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT};
}
static VkResult vkCreateImage(VkDevice dev,const VkImageCreateInfo *ci,const VkAllocationCallbacks *a,VkImage *out) {
    (void)dev;(void)a; if(++create_calls==fail_n && fail_alloc==1)return VK_ERROR_OUT_OF_DEVICE_MEMORY;assert(nimages<16);assert(ci->samples==VK_SAMPLE_COUNT_1_BIT);
    assert(ci->usage==(VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    assert(ci->imageType==VK_IMAGE_TYPE_2D && ci->arrayLayers==1 && ci->mipLevels==1);
    *out=(VkImage)(uintptr_t)(nimages+1); images[nimages++]=(vkimg_t){.img=*out,.fmt=ci->format,.w=ci->extent.width,.h=ci->extent.height,.d=1,.layers=1,.levels=1,.samples=1};return VK_SUCCESS;
}
static void vkGetImageMemoryRequirements(VkDevice d,VkImage im,VkMemoryRequirements *r) {(void)d;(void)im;*r=(VkMemoryRequirements){.size=4096,.memoryTypeBits=1};}
static VkResult vkAllocateMemory(VkDevice d,const VkMemoryAllocateInfo *a,const VkAllocationCallbacks *p,VkDeviceMemory *out) {(void)d;(void)a;(void)p;direct_allocs++;if(fail_alloc==2 && create_calls==fail_n)return VK_ERROR_OUT_OF_DEVICE_MEMORY;*out=(VkDeviceMemory)(uintptr_t)1;return VK_SUCCESS;}
static VkResult vkBindImageMemory(VkDevice d,VkImage i,VkDeviceMemory m,VkDeviceSize off) {(void)d;(void)i;(void)m;bound_offset=off;return fail_alloc==3 && create_calls==fail_n?VK_ERROR_OUT_OF_DEVICE_MEMORY:VK_SUCCESS;}
static void vkCmdPipelineBarrier(VkCommandBuffer cb,VkPipelineStageFlags srcstage,VkPipelineStageFlags dststage,VkDependencyFlags flags,uint32_t nm,const VkMemoryBarrier *mb,uint32_t nb,const VkBufferMemoryBarrier *bb,uint32_t ni,const VkImageMemoryBarrier *ib) {
    (void)cb;
    if(nm) {
        assert(!flags&&nm==1&&mb&&!nb&&!bb&&!ni&&!ib);
        assert(srcstage==VK_PIPELINE_STAGE_TRANSFER_BIT&&dststage==VK_PIPELINE_STAGE_TRANSFER_BIT);
        assert(mb->srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT&&
            mb->dstAccessMask==(VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT));
        ++chain_barriers;++barriers;return;
    }
    assert(!flags && !nm && !mb && !nb && !bb && ni==1);
    assert(ib->newLayout==VK_IMAGE_LAYOUT_GENERAL && (uintptr_t)ib->image>2);
    assert(ib->srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED && ib->dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED);
    VkImageSubresourceRange range=ib->subresourceRange;
    assert(range.aspectMask==images[0].aspect && !range.baseMipLevel && range.levelCount==1 &&
           !range.baseArrayLayer && range.layerCount==1);
    if(ib->oldLayout==VK_IMAGE_LAYOUT_UNDEFINED) {
        unsigned index=(unsigned)(uintptr_t)ib->image-1;
        assert(index<16 && dststage==VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkAccessFlags access=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        assert(ib->dstAccessMask==access);
        if(initial_transition[index]) {
            assert(srcstage==VK_PIPELINE_STAGE_TRANSFER_BIT && ib->srcAccessMask==access);
            reused_barriers++;
        } else assert(srcstage==VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT && !ib->srcAccessMask);
        initial_transition[index]=1;
    } else {
        assert(ib->oldLayout==VK_IMAGE_LAYOUT_GENERAL);
        assert(srcstage==VK_PIPELINE_STAGE_TRANSFER_BIT && dststage==VK_PIPELINE_STAGE_TRANSFER_BIT);
        assert(ib->srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT && ib->dstAccessMask==VK_ACCESS_TRANSFER_READ_BIT);
    }
    barriers++;
}
static VkDeviceMemory vk_image_memory(const VkMemoryRequirements *r,uint32_t type,VkDeviceSize *off,void **sub) {
    (void)r;(void)type;pool_calls++;*off=0;*sub=NULL;if(fail_alloc==2 && create_calls==fail_n)return VK_NULL_HANDLE;
    if(!dedicated){*off=4096;*sub=&slot_cookie;}return (VkDeviceMemory)(uintptr_t)1;
}
static void vkDestroyImage(VkDevice dev,VkImage im,const VkAllocationCallbacks *a) {(void)dev;(void)a;assert((uintptr_t)im>2);destroyed++;}
static void vkFreeMemory(VkDevice dev,VkDeviceMemory m,const VkAllocationCallbacks *a){(void)dev;(void)a;assert(m);freed_memories++;}
static void vk_defer_free_image(VkImage im,VkDeviceMemory m) {assert((uintptr_t)im>2 && m);retired++;direct_retired++;}
static void vk_defer_free_image_sub(VkImage im,void *sub) {assert((uintptr_t)im>2 && sub==&slot_cookie);retired++;pooled_retired++;}
static int depth_scale(VkCommandBuffer cb,vkimg_t *s,vkimg_t *d,VkImageSubresourceLayers ss,VkImageSubresourceLayers ds,const p_copy_t2t *c) {(void)cb;(void)s;(void)d;(void)ss;(void)ds;(void)c;abort();}
static int model_slices,layer_bytes[16],temp_byte[16];
static void vkCmdCopyImage(VkCommandBuffer cb,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageCopy *r) {
    (void)cb;(void)sl;(void)dl;assert(n>=1 && n<=16);copies+=(int)n;last_copy=*r;if(n==2) last_stencil_copy=r[1];last_copy_src=s;last_copy_dst=d;
    if(model_slices) {
        assert(n==1&&r->extent.depth==1&&r->srcSubresource.layerCount==1&&r->dstSubresource.layerCount==1);
        unsigned a=r->srcSubresource.baseArrayLayer+r->srcOffset.z;
        unsigned b=r->dstSubresource.baseArrayLayer+r->dstOffset.z;
        assert(a<16&&b<16&&(s!=d||a!=b));
        int val=s==images[0].img?layer_bytes[a]:temp_byte[(uintptr_t)s-1];
        if(d==images[0].img)layer_bytes[b]=val;else temp_byte[(uintptr_t)d-1]=val;
    }
    last_copy_region_count=n;memcpy(last_copy_regions,r,n*sizeof *r);
    if (d==images[1].img) for(uint32_t i=0;i<n;++i) if(r[i].dstSubresource.layerCount==1&&r[i].dstSubresource.baseArrayLayer<32) dst_layer_mask|=1u<<r[i].dstSubresource.baseArrayLayer;
}
static void vkCmdResolveImage(VkCommandBuffer cb,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageResolve *r) {
    (void)cb;(void)sl;(void)dl;assert(n==1);assert(by_handle(s)->fmt==by_handle(d)->fmt);assert(by_handle(s)->samples>1 && by_handle(d)->samples==1);
    resolves++;last_resolve=*r;last_resolve_src=s;last_resolve_dst=d;
}
static void vkCmdBlitImage(VkCommandBuffer cb,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageBlit *r,VkFilter filter) {
    (void)cb;(void)sl;(void)dl;assert(n==1);blits++;last_blit=*r;last_filter=filter;blit_src_fmt=by_handle(s)->fmt;blit_dst_fmt=by_handle(d)->fmt;
    if(model_slices) {
        assert(s!=d && s!=images[0].img && r->srcSubresource.layerCount==1);
        int val=temp_byte[(uintptr_t)s-1];
        if(d==images[0].img) layer_bytes[r->dstSubresource.baseArrayLayer]=val;
        else temp_byte[(uintptr_t)d-1]=val;
    }
    if(d==images[1].img&&r->dstSubresource.layerCount==1&&r->dstSubresource.baseArrayLayer<32) dst_layer_mask|=1u<<r->dstSubresource.baseArrayLayer;
}
static void vkCmdClearColorImage(VkCommandBuffer cb,VkImage im,VkImageLayout l,const VkClearColorValue *v,uint32_t n,const VkImageSubresourceRange *r) {(void)cb;(void)im;(void)l;(void)r;assert(n==1);last_clear=*v;native_clears++;}
static void vkCmdClearDepthStencilImage(VkCommandBuffer cb,VkImage im,VkImageLayout l,const VkClearDepthStencilValue *v,uint32_t n,const VkImageSubresourceRange *r) {(void)cb;(void)im;(void)l;assert(n==1);depth_value=*v;scoped_range=*r;depth_native++;}
static int g_pd_state, g_pd_full;
static void surface_transfer(const vkimg_t *im, VkImageSubresourceLayers sub, const char *role,
                             const char *status) {
    (void)im; (void)sub; (void)role; (void)status;
    abort();
}
static void surface_clear(const vkimg_t *im, VkImageSubresourceRange range, const VkClearValue *clear) {
    (void)im; (void)range; (void)clear;
    abort();
}
#include "nxnative/dm/android/gfx_vk_direct_blit.h"
static int clear_tex_region(VkCommandBuffer cb,vkimg_t *im,VkFormat fmt,VkImageSubresourceRange rg,
        VkRect2D rect,uint32_t w,uint32_t h,unsigned mask,VkClearColorValue value) {
    (void)cb;(void)im;(void)fmt;(void)w;(void)h;
    scoped_calls++;scoped_mask=mask;scoped_rect=rect;scoped_range=rg;last_clear=value;
    return !scoped_fail;
}
static int clear_tex_depth_region(VkCommandBuffer cb,vkimg_t *im,VkImageSubresourceRange rg,VkRect2D rect,VkClearDepthStencilValue value) {
    (void)cb;(void)im;depth_scoped++;scoped_range=rg;scoped_rect=rect;depth_value=value;return !scoped_fail;
}
static int direct_draw_enabled,direct_draw_calls;
static int direct_format_blit(VkCommandBuffer cb,vkimg_t *s,vkimg_t *d,const vkfmt_t *sf,const vkfmt_t *df,const p_copy_t2t *c) {
    (void)cb;
    if (!direct_draw_enabled || !vk_direct_blit_admit(s,d,sf,df,c)) return 0;
    direct_draw_calls++;
    return 1;
}
/* FUNCTIONS */
static p_copy_t2t setup(int fmt,VkFormat sf,VkFormat df) {
    src=(tex_t){.d={.format=fmt}};dst=src;nimages=2;copies=blits=resolves=retired=barriers=same_image=red_calls=0;fail_alloc=dedicated=direct_allocs=pool_calls=pooled_retired=direct_retired=destroyed=0;bound_offset=0;create_calls=0;fail_n=1;
    memset(initial_transition,0,sizeof initial_transition);reused_barriers=0;chain_barriers=0;dst_layer_mask=0;scoped_calls=scoped_mask=native_clears=depth_scoped=depth_native=0;scoped_fail=0;alias_sync_fail=alias_sync_calls=alias_base_ok=alias_base_calls=0;ended_passes=0;
    images[0]=(vkimg_t){.img=(VkImage)(uintptr_t)1,.fmt=sf,.w=32,.h=32,.d=1,.levels=2,.layers=4,.samples=1,.aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    images[1]=images[0];images[1].img=(VkImage)(uintptr_t)2;images[1].fmt=df;
    return (p_copy_t2t){.src=&src,.dst=&dst,.sr={1,2,1,4,4,1},.dr={3,4,2,4,4,1},.has_sv=1,.has_dv=1,.sv={.set_levels=1,.base_level=1},.dv={.set_levels=1,.base_level=1}};
}
int main(int argc,char **argv) {
    assert(argc==2);
    if (!strcmp(argv[1],"clear_bounds")) {
        setup(NVN_FORMAT_RGBA8I,VK_FORMAT_R8G8B8A8_SINT,VK_FORMAT_R8G8B8A8_SINT);
        p_clear_tex signed_clear={.tex=&dst,.mask=15,.r={0,0,0,32,32,1},
            .is_uint=NVN_CLEAR_TEX_SIGNED,.c.i={-128,-1,0,127}};
        clear_tex(&signed_clear);
        assert(native_clears==1&&last_clear.int32[0]==-128&&last_clear.int32[1]==-1);
        signed_clear.mask=5;signed_clear.r.width=4;
        clear_tex(&signed_clear);
        assert(scoped_calls==1&&scoped_mask==5&&last_clear.int32[0]==-128);
        setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        p_clear_tex c={.tex=&dst,.mask=15,.r={0,0,0,16,16,1},.c.f={0.5f,0.25f,1.0f,1.0f},.has_view=1,
            .view={.set_levels=1,.base_level=32}};
        clear_tex(&c);assert(!barriers&&red_calls==1);
        c.view.base_level=1;c.view.set_layers=1;c.view.min_layer=1;c.r.zoffset=-1;
        clear_tex(&c);assert(!barriers&&red_calls==2);
        c.r.zoffset=2;c.r.depth=2;clear_tex(&c);assert(!barriers&&red_calls==3);
        c.r.zoffset=0;c.r.depth=2;clear_tex(&c);assert(barriers==2&&red_calls==3&&last_clear.float32[0]==0.5f);
    }
    if (!strcmp(argv[1],"clear_alias_certificate")) {
        for(int mode=0;mode<6;mode++){
            int single=mode==0;
            VkFormat fmt=single?VK_FORMAT_R8_UNORM:VK_FORMAT_R8G8B8A8_UNORM;
            setup(single?NVN_FORMAT_R8:NVN_FORMAT_RGBA8,fmt,fmt);
            vkimg_t *im=&images[1];
            im->pool=1;im->off=0;im->size=4096;im->levels=im->layers=1;
            im->layout=VK_IMAGE_LAYOUT_GENERAL;im->vtype=VK_IMAGE_VIEW_TYPE_2D;
            im->plain_alias_layout.bpb=single?1:4;
            p_clear_tex c={.tex=&dst,.mask=single?1:8,.r={0,0,0,32,32,1}};
            alias_base_ok=mode!=2;
            if(mode==1||mode==2||mode==3)c.r.width=8;
            if(mode==3)scoped_fail=1;
            if(mode==4)c.mask=0;
            if(mode==5)c.has_view=1;
            uint64_t rev=g_guest_clear_revision;
            clear_tex(&c);
            if(mode==0)assert(native_clears==1&&!scoped_calls&&!alias_base_calls&&im->plain_alias_write==im->wseq&&im->wseq&&g_guest_clear_revision==rev+1);
            if(mode==1)assert(scoped_calls==1&&alias_base_calls==1&&im->plain_alias_write==im->wseq&&im->wseq&&g_guest_clear_revision==rev+1);
            if(mode==2)assert(scoped_calls==1&&alias_base_calls==1&&im->wseq&&!im->plain_alias_write&&g_guest_clear_revision==rev);
            if(mode==3)assert(scoped_calls==1&&!alias_base_calls&&!im->wseq&&g_guest_clear_revision==rev);
            if(mode==4)assert(!ended_passes&&!scoped_calls&&!native_clears&&!im->wseq&&g_guest_clear_revision==rev);
            if(mode==5)assert(scoped_calls==1&&!alias_base_calls&&im->wseq&&!im->plain_alias_write&&g_guest_clear_revision==rev);
        }
    }
    if (!strcmp(argv[1],"clear_scope")) {
        for(int rg=0;rg<2;rg++) {
            int format=rg?NVN_FORMAT_RG8:NVN_FORMAT_R8;
            VkFormat vk=rg?VK_FORMAT_R8G8_UNORM:VK_FORMAT_R8_UNORM;
            setup(format,vk,vk);
            p_clear_tex c={.tex=&dst,.mask=rg?3:1,.r={0,0,0,32,32,1},.c.f={.25f,.75f,0,1}};
            clear_tex(&c);assert(native_clears==1&&!scoped_calls&&images[1].gpu_w);
            c.mask=8;clear_tex(&c);assert(native_clears==1&&!scoped_calls);
            c.mask=rg?3:1;c.r.width=8;clear_tex(&c);assert(native_clears==1&&scoped_calls==1&&scoped_mask==15);
            if(rg){c.mask=1;clear_tex(&c);assert(scoped_calls==2&&scoped_mask==1);}
            assert(clear_native_channels(format,VK_FORMAT_R8G8B8A8_UNORM)==15);
        }
        setup(NVN_FORMAT_DEPTH24_STENCIL8,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT);
        images[1].aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        p_clear_tex depth={.tex=&dst,.mask=15,.r={2,3,1,4,5,2},.has_view=1,.view={.set_levels=1,.base_level=1}};
        depth.c.f[0]=.625f;depth.c.u[1]=37;
        clear_tex(&depth);assert(depth_scoped==1&&!depth_native&&images[1].gpu_w&&depth_value.depth==.625f&&depth_value.stencil==37);
        assert(scoped_range.aspectMask==6&&scoped_range.baseMipLevel==1&&scoped_range.baseArrayLayer==1&&scoped_range.layerCount==2);
        depth.mask=1;clear_tex(&depth);assert(depth_scoped==1&&!depth_native);
        depth.mask=15;images[1].nvn_format=0x31;
        clear_tex(&depth);assert(depth_scoped==2&&scoped_range.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT);
        depth.r.xoffset=depth.r.yoffset=0;depth.r.width=depth.r.height=16;
        clear_tex(&depth);assert(depth_native==1&&scoped_range.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT);
        setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        p_clear_tex c={.tex=&dst,.mask=8,.r={2,3,1,4,5,2},.c.f={.1f,.2f,.3f,.4f},.has_view=1,
            .view={.set_levels=1,.base_level=1}};
        clear_tex(&c);assert(scoped_calls==1&&!native_clears&&scoped_mask==8&&images[1].gpu_w);
        assert(scoped_rect.offset.x==2&&scoped_rect.offset.y==3&&scoped_rect.extent.width==4&&scoped_rect.extent.height==5);
        assert(scoped_range.baseMipLevel==1&&scoped_range.baseArrayLayer==1&&scoped_range.layerCount==2);
        c.mask=0;clear_tex(&c);assert(scoped_calls==1&&!native_clears);
        c.mask=15;c.r.xoffset=15;clear_tex(&c);assert(scoped_calls==1&&!native_clears);
        c.r.xoffset=0;c.r.yoffset=0;c.r.width=c.r.height=16;
        clear_tex(&c);assert(scoped_calls==1&&native_clears==1);
        setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        c.mask=8;scoped_fail=1;clear_tex(&c);assert(scoped_calls==1&&!native_clears&&!images[1].gpu_w);
        setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        images[1].layers=1;images[1].d=8;images[1].vtype=VK_IMAGE_VIEW_TYPE_3D;
        c.mask=15;c.r.zoffset=1;c.r.depth=2;clear_tex(&c);
        assert(!scoped_calls&&!native_clears&&!images[1].gpu_w);
        images[1].cflags=VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        clear_tex(&c);assert(scoped_calls==1&&!native_clears&&images[1].gpu_w);
        assert(scoped_range.baseMipLevel==1&&scoped_range.baseArrayLayer==1&&scoped_range.layerCount==2);
        c.r.zoffset=3;clear_tex(&c);assert(scoped_calls==1&&!native_clears);
        c.r.zoffset=0;c.r.depth=4;clear_tex(&c);assert(scoped_calls==1&&native_clears==1);
        c.mask=8;c.r.zoffset=1;c.r.depth=1;clear_tex(&c);
        assert(scoped_calls==2&&native_clears==1&&scoped_mask==8&&scoped_range.baseArrayLayer==1&&scoped_range.layerCount==1);
    }
    if (!strcmp(argv[1],"direct_format_admission")) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        c.has_sv=c.has_dv=0;
        c.sr=(NVNcopyRegion){0,0,0,32,32,1};
        c.dr=(NVNcopyRegion){0,0,0,16,16,1};
        images[1].w=images[1].h=16;
        for (int i=0;i<2;i++) {
            images[i].levels=images[i].layers=1;
            images[i].vtype=VK_IMAGE_VIEW_TYPE_2D;
            images[i].cflags=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
            images[i].usage=i?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_SAMPLED_BIT;
        }
        const vkfmt_t *f=vk_fmt(NVN_FORMAT_RGBA8_SRGB);
        assert(vk_direct_blit_admit(&images[0],&images[1],f,f,&c));
        images[1].fixed_fmt=1;
        assert(!vk_direct_blit_admit(&images[0],&images[1],f,f,&c));
        images[1].fmt2=f->vk;
        assert(vk_direct_blit_admit(&images[0],&images[1],f,f,&c));
        images[0].novl=1;
        assert(!vk_direct_blit_admit(&images[0],&images[1],f,f,&c));
        images[0].novl=0;
        c.sr.width=31;
        assert(!vk_direct_blit_admit(&images[0],&images[1],f,f,&c));
        c.sr.width=32;
        images[0].pool=images[1].pool=1;
        images[0].size=images[1].size=4096;
        images[1].off=2048;
        assert(!vk_direct_blit_admit(&images[0],&images[1],f,f,&c));
        images[1].off=4096;
        direct_draw_enabled=1;
        copy_t2t(&c);
        assert(direct_draw_calls==1 && !copies && !blits && !create_calls && images[1].gpu_w);
        assert(barriers==2);
    }
    if (!strcmp(argv[1],"physical_display")) {
        for (unsigned scale=50;scale<=75;scale+=25) for(int linear=0;linear<2;linear++) {
            p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
            src.d.target=dst.d.target=NVN_TEXTURE_TARGET_2D;
            src.d.width=dst.d.width=32;src.d.height=dst.d.height=32;
            src.d.depth=dst.d.depth=src.d.levels=dst.d.levels=1;dst.d.flags=NVN_TEXTURE_FLAGS_DISPLAY;
            c.has_sv=c.has_dv=0;c.sr=c.dr=(NVNcopyRegion){0,0,0,32,32,1};c.flags=linear;
            images[0].levels=images[1].levels=images[0].layers=images[1].layers=1;
            images[0].usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;images[1].usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            physical=(vk_rs_variant){.physical_w=32*scale/100,.physical_h=32*scale/100,.logical_w=32,.logical_h=32,.image=images[0].img};
            images[0].rs_backing=&physical;g_rs_replay=scaled_active=1;scaled_lookups=0;
            g_rs_scope_end=linear?(const uint8_t *)&physical:NULL;
            offered=0;
            copy_t2t(&c);
            assert(blits==1 && !copies && !resolves && !retired && !create_calls && scaled_lookups==1);
            assert(last_blit.srcOffsets[1].x==(int32_t)physical.physical_w && last_blit.srcOffsets[1].y==(int32_t)physical.physical_h);
            assert(last_blit.dstOffsets[1].x==32 && last_blit.dstOffsets[1].y==32);
            assert(last_filter==(linear?VK_FILTER_LINEAR:VK_FILTER_NEAREST) && images[1].gpu_w);
            assert(offered==(unsigned)linear);
            scaled_active=g_rs_replay=0;
        }
    }
    if (!strcmp(argv[1], "depth_stencil_native_and_scaled")) {
        const VkFormat fmt[]={VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT};
        const int guest[]={0x35,0x35,0x36};
        for(unsigned i=0;i<3;i++) {
            p_copy_t2t c=setup(guest[i],fmt[i],fmt[i]);
            images[0].nvn_format=images[1].nvn_format=guest[i];
            images[0].aspect=images[1].aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
            copy_t2t(&c);
            assert(copies==2&&!blits&&last_copy.srcSubresource.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT);
            assert(last_stencil_copy.srcSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT);
            c.dr.width=2;c.dr.height=2;c.flags=1;
            copy_t2t(&c);
            assert(blits==2&&last_blit.srcSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT&&last_filter==VK_FILTER_NEAREST);
        }
        p_copy_t2t c=setup(0x31,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT);
        images[0].nvn_format=images[1].nvn_format=0x31;
        images[0].aspect=images[1].aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        copy_t2t(&c);
        assert(copies==1&&last_copy.srcSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT&&last_copy.dstSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT);
        c.dr.width=2;copy_t2t(&c);
        assert(blits==1&&last_blit.srcSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT);
    }
    if (!strcmp(argv[1], "depth_overlap")) {
        const VkFormat formats[]={VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_D16_UNORM};
        const int guest[]={0x35,0x36,0x31,NVN_FORMAT_DEPTH16};
        for(int i=0;i<4;i++)for(int mode=0;mode<3;mode++) {
            p_copy_t2t c=setup(guest[i],formats[i],formats[i]);
            same_image=1;images[0].nvn_format=guest[i];images[0].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            images[0].aspect=i==3?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
            c.dr=c.sr;c.dr.xoffset++;
            if (mode==1) {c.dr.width=2;c.flags=5;}
            if (mode==2) fail_alloc=1;
            copy_t2t(&c);
            assert(create_calls==1);
            if(mode==2){assert(!copies&&!blits&&!images[0].gpu_w);continue;}
            int planes=i<2?2:1;
            assert(images[0].gpu_w&&copies==(mode?planes:2*planes)&&blits==(mode?planes:0));
            assert(last_copy.srcSubresource.aspectMask==(i==2?VK_IMAGE_ASPECT_STENCIL_BIT:VK_IMAGE_ASPECT_DEPTH_BIT));
            if(planes==2)assert(last_stencil_copy.dstSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT);
            if(mode) {
                assert(last_filter==VK_FILTER_NEAREST&&last_blit.dstOffsets[0].x>last_blit.dstOffsets[1].x);
                assert(last_blit.dstSubresource.aspectMask==(i==3?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_STENCIL_BIT));
            } else assert(last_copy_dst==images[0].img&&last_copy_src!=last_copy_dst);
        }
    }
    if (!strcmp(argv[1], "overlap_and_mirror_z")) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        same_image=1;c.dr=c.sr;c.dr.xoffset++;
        copy_t2t(&c);assert(copies==2&&!blits&&last_copy_src!=last_copy_dst&&last_copy_dst==images[0].img);
        c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        same_image=1;c.dr=c.sr;c.dr.xoffset+=8;
        copy_t2t(&c);assert(copies==1&&!create_calls&&last_copy_src==last_copy_dst);
        c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        same_image=1;c.dr=c.sr;c.flags=4;
        copy_t2t(&c);assert(copies==1&&blits==1&&create_calls==1);
        c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        same_image=1;c.dr=c.sr;c.dr.xoffset++;c.sr.depth=c.dr.depth=2;
        copy_t2t(&c);assert(!copies&&!blits&&!create_calls&&red_calls==1);
        c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        for(int i=0;i<2;i++){images[i].layers=1;images[i].d=8;images[i].vtype=VK_IMAGE_VIEW_TYPE_3D;}
        c.sr.depth=c.dr.depth=2;c.flags=16;
        copy_t2t(&c);assert(!copies&&blits==1&&last_blit.srcOffsets[0].z==1&&last_blit.srcOffsets[1].z==3&&last_blit.dstOffsets[0].z==4&&last_blit.dstOffsets[1].z==2);
        c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        c.sr.depth=c.dr.depth=2;c.flags=16;
        copy_t2t(&c);assert(copies==2&&!blits&&!create_calls&&last_copy_region_count==2);
        assert(last_copy_regions[0].srcSubresource.baseArrayLayer==1&&last_copy_regions[0].dstSubresource.baseArrayLayer==3);
        assert(last_copy_regions[1].srcSubresource.baseArrayLayer==2&&last_copy_regions[1].dstSubresource.baseArrayLayer==2);
        c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        same_image=1;c.dr=c.sr;c.sr.depth=c.dr.depth=2;c.flags=16;
        copy_t2t(&c);assert(!copies&&!blits&&!create_calls&&red_calls==1);
        c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        images[0].layers=images[1].layers=64;c.sr.depth=c.dr.depth=33;c.flags=16;
        copy_t2t(&c);assert(copies==33&&!blits&&!create_calls&&last_copy_region_count==1);
        assert(last_copy.srcSubresource.baseArrayLayer==33&&last_copy.dstSubresource.baseArrayLayer==2);
    }
    if (!strcmp(argv[1], "array_overlap")) {
        model_slices=1;
        for(int n=2;n<=8;n++)for(int a=0;a+n<=10;a++)for(int b=0;b+n<=10;b++) {
            if(abs(a-b)>=n) continue;
            p_copy_t2t c=setup(NVN_FORMAT_RGBA_DXT5,VK_FORMAT_BC3_UNORM_BLOCK,VK_FORMAT_BC3_UNORM_BLOCK);
            same_image=1;images[0].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;images[0].layers=10;
            c.sr.xoffset=c.sr.yoffset=4;c.dr=c.sr;c.sr.zoffset=a;c.dr.zoffset=b;
            c.sr.depth=c.dr.depth=n;c.flags=CF_MIRROR_Z;
            for(int i=0;i<10;i++)layer_bytes[i]=i;
            copy_t2t(&c);
            assert(!red_calls&&images[0].gpu_w&&create_calls==1);
            for(int i=0;i<10;i++) assert(layer_bytes[i]==(i>=b&&i<b+n?a+n-1-(i-b):i));
        }
        for(int fail=0;fail<2;fail++){
            p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
            same_image=1;images[0].vtype=VK_IMAGE_VIEW_TYPE_3D;images[0].layers=1;images[0].d=16;
            c.dr=c.sr;c.dr.xoffset++;c.sr.depth=c.dr.depth=4;fail_alloc=fail;
            for(int i=0;i<8;i++)layer_bytes[i]=i;
            copy_t2t(&c);
            assert(copies==(fail?0:8)&&images[0].gpu_w==!fail);
            for(int i=0;i<8;i++)assert(layer_bytes[i]==i);
        }
        model_slices=0;
        for(int staged=0;staged<2;staged++){
            p_copy_t2t c=setup(staged?NVN_FORMAT_RGBA8_SRGB:NVN_FORMAT_RGBA8,
                VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
            images[0].vtype=images[1].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            c.sr.depth=c.dr.depth=2;c.dr.width=8;c.flags=CF_MIRROR_X|CF_MIRROR_Z;
            copy_t2t(&c);
            assert(blits==2&&dst_layer_mask==12&&images[1].gpu_w&&!red_calls);
            assert(last_blit.dstOffsets[0].x>last_blit.dstOffsets[1].x);
            if(staged)assert(last_copy.dstSubresource.baseArrayLayer==2&&copies==4);
            else assert(last_blit.dstSubresource.baseArrayLayer==2&&!copies&&!chain_barriers);
        }
        for(int vol=0;vol<2;vol++) for(int reverse=0;reverse<2;reverse++) {
            p_copy_t2t c=setup(NVN_FORMAT_RGBA_DXT5,VK_FORMAT_BC3_UNORM_BLOCK,VK_FORMAT_BC3_UNORM_BLOCK);
            same_image=1;images[0].vtype=vol?VK_IMAGE_VIEW_TYPE_3D:VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            images[0].layers=vol?1:8;images[0].d=vol?16:1;
            c.sr.xoffset=c.sr.yoffset=4;c.dr=c.sr;
            c.sr.zoffset=reverse?3:1;c.dr.zoffset=reverse?1:3;
            c.sr.depth=c.dr.depth=4;
            copy_t2t(&c);
            assert(copies==2&&chain_barriers==1&&!red_calls&&!create_calls&&images[0].gpu_w);
            assert(last_copy.extent.depth==(vol?2:1));
            assert(last_copy.srcSubresource.layerCount==(vol?1:2));
            assert((vol?(unsigned)last_copy.srcOffset.z:last_copy.srcSubresource.baseArrayLayer)==(reverse?5u:1u));
        }
        for (int reverse=0;reverse<2;++reverse) {
            p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
            same_image=1;images[0].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;images[0].layers=8;
            c.dr=c.sr;c.sr.zoffset=reverse?3:1;c.dr.zoffset=reverse?1:3;
            c.sr.depth=c.dr.depth=4;
            copy_t2t(&c);
            assert(copies==2&&!blits&&!create_calls&&!red_calls&&images[0].gpu_w&&chain_barriers==1);
            assert(last_copy.srcSubresource.layerCount==2&&last_copy.dstSubresource.layerCount==2);
            assert(last_copy.srcSubresource.baseArrayLayer==(reverse?5:1));
            assert(last_copy.dstSubresource.baseArrayLayer==3);
        }
        for (int fail=0;fail<2;++fail) {
            p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
            same_image=1;images[0].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;images[0].layers=8;
            c.dr=c.sr;c.dr.xoffset++;c.sr.depth=c.dr.depth=4;
            if (fail) fail_alloc=1;
            copy_t2t(&c);
            assert(create_calls==1&&!blits);
            if (fail) assert(!copies&&!images[0].gpu_w&&red_calls==1);
            else {
                assert(copies==8&&retired==1&&images[0].gpu_w&&!red_calls&&chain_barriers==3);
                assert(last_copy.dstSubresource.baseArrayLayer==4&&last_copy.dstSubresource.layerCount==1);
                assert(last_copy.srcSubresource.baseArrayLayer==0&&last_copy.srcSubresource.layerCount==1);
            }
        }
    }
    if (!strcmp(argv[1], "compressed_copy_blocks")) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA_DXT5,VK_FORMAT_BC3_UNORM_BLOCK,VK_FORMAT_BC3_UNORM_BLOCK);
        copy_t2t(&c);assert(!copies&&!blits&&red_calls==1);
        c.sr.xoffset=c.sr.yoffset=c.dr.xoffset=c.dr.yoffset=4;
        copy_t2t(&c);assert(copies==1);
        c.sr.width=c.dr.width=3;copy_t2t(&c);assert(copies==1&&red_calls==2);
        images[0].w=images[1].w=14;copy_t2t(&c);assert(copies==2&&last_copy.extent.width==3);
        images[1].w=16;copy_t2t(&c);assert(copies==2&&red_calls==3);
        c=setup(NVN_FORMAT_RGBA_ASTC_5x4,VK_FORMAT_ASTC_5x4_UNORM_BLOCK,VK_FORMAT_ASTC_5x4_UNORM_BLOCK);
        c.sr.xoffset=c.dr.xoffset=5;c.sr.yoffset=c.dr.yoffset=4;c.sr.width=c.dr.width=5;
        copy_t2t(&c);assert(copies==1);
        c.sr.xoffset=4;copy_t2t(&c);assert(copies==1&&red_calls==1);
        c=setup(NVN_FORMAT_RGBA_DXT5,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        copy_t2t(&c);assert(copies==1&&!red_calls);
    }
    if (!strcmp(argv[1], "array_staging")) {
        for (int mode=1;mode<=3;++mode) {
            p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,
                mode&1?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_SRGB,
                mode&2?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_SRGB);
            images[0].vtype=images[1].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            c.sr.depth=c.dr.depth=2;c.flags=13;c.dr.width=8;
            copy_t2t(&c);
            unsigned need=!!(mode&1)+!!(mode&2);
            assert(blits==2&&copies==(int)(need*2)&&create_calls==(int)need&&retired==(int)need&&chain_barriers==1);
            assert(dst_layer_mask==12&&images[1].gpu_w&&last_filter==VK_FILTER_LINEAR);
            assert(last_blit.dstOffsets[0].x>last_blit.dstOffsets[1].x&&last_blit.dstOffsets[0].y>last_blit.dstOffsets[1].y);
        }
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_R8G8B8A8_UNORM);
        images[0].vtype=images[1].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;images[0].samples=4;c.sv.base_level=0;c.flags=DM_COPY_RESOLVE;
        c.sr.depth=c.dr.depth=2;
        copy_t2t(&c);assert(resolves==2&&copies==2&&!blits&&create_calls==1&&retired==1&&dst_layer_mask==12&&images[1].gpu_w);
        c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        images[0].vtype=images[1].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        c.sr.depth=c.dr.depth=2;c.flags=4;fail_alloc=1;fail_n=2;
        copy_t2t(&c);assert(!copies&&!blits&&!resolves&&create_calls==2&&!dst_layer_mask&&!images[1].gpu_w);
        c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        images[0].vtype=images[1].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        same_image=1;c.dr=c.sr;c.sr.depth=c.dr.depth=2;c.flags=4;
        copy_t2t(&c);assert(copies==4&&blits==2&&create_calls==2&&images[0].gpu_w);
    }
    if (!strcmp(argv[1], "array_blit_overlap")) {
        model_slices=1;
        for(int srgb=0;srgb<2;srgb++)for(int rev=0;rev<2;rev++)
        for(int n=2;n<=8;n++)for(int a=0;a+n<=10;a++)for(int b=0;b+n<=10;b++) {
            if(abs(a-b)>=n) continue;
            p_copy_t2t c=setup(srgb?NVN_FORMAT_RGBA8_SRGB:NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
            same_image=1;images[0].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;images[0].layers=10;
            c.dr=c.sr;c.sr.zoffset=a;c.dr.zoffset=b;c.dr.width=2;
            c.sr.depth=c.dr.depth=n;c.flags=5|(rev?CF_MIRROR_Z:0);
            for(int i=0;i<10;i++)layer_bytes[i]=i;
            copy_t2t(&c);
            assert(!red_calls&&images[0].gpu_w&&blits==n&&chain_barriers==n-1);
            assert(create_calls==1+srgb+(rev&&abs(a-b)<n-1));
            assert(last_blit.dstOffsets[0].x>last_blit.dstOffsets[1].x&&last_filter==VK_FILTER_LINEAR);
            for(int i=0;i<10;i++)assert(layer_bytes[i]==(i>=b&&i<b+n?a+(rev?n-1-(i-b):i-b):i));
        }
        for(int fail=1;fail<=3;fail++) {
            p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
            same_image=1;images[0].vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            c.dr=c.sr;c.sr.depth=c.dr.depth=2;c.flags=4|CF_MIRROR_Z;fail_alloc=1;fail_n=fail;
            copy_t2t(&c);
            assert(create_calls==fail&&!copies&&!blits&&!images[0].gpu_w);
        }
    }
    if (!strcmp(argv[1], "copy_z_geometry")) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        c.sr.depth=c.dr.depth=2;
        copy_t2t(&c);assert(copies==1&&last_copy.srcSubresource.layerCount==2&&last_copy.dstSubresource.layerCount==2);
        assert(last_copy.srcSubresource.baseArrayLayer==1&&last_copy.dstSubresource.baseArrayLayer==2&&last_copy.extent.depth==1);
        c.dr.depth=3;copy_t2t(&c);assert(copies==1&&!blits);
        c.dr.depth=1;copy_t2t(&c);assert(copies==1&&!blits);
        c.dr.depth=2;c.flags=4;copy_t2t(&c);
        assert(blits==1&&last_blit.srcSubresource.layerCount==2&&last_blit.dstSubresource.layerCount==2);
        c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        for(int i=0;i<2;i++){images[i].layers=1;images[i].d=8;images[i].vtype=VK_IMAGE_VIEW_TYPE_3D;}
        c.sr.depth=c.dr.depth=2;
        copy_t2t(&c);assert(copies==1&&last_copy.srcOffset.z==1&&last_copy.dstOffset.z==2&&last_copy.extent.depth==2);
        c.dr.zoffset=3;copy_t2t(&c);assert(copies==1&&!blits);
        c.dr.zoffset=2;c.flags=8;copy_t2t(&c);assert(blits==1&&last_blit.srcOffsets[0].z==1&&last_blit.srcOffsets[1].z==3&&last_blit.dstOffsets[0].z==2&&last_blit.dstOffsets[1].z==4);
        c.sr.zoffset=-1;copy_t2t(&c);assert(blits==1&&copies==1);
        c.sr.zoffset=1;c.sr.depth=c.dr.depth=-1;copy_t2t(&c);assert(blits==1&&copies==1);
        c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        c.sr.depth=c.dr.depth=2;c.flags=4;
        copy_t2t(&c);assert(!copies&&!blits&&!create_calls);
    }
    if (!strcmp(argv[1], "blit_numeric")) {
        const int formats[]={NVN_FORMAT_RGBA8,NVN_FORMAT_RGBA8UI,NVN_FORMAT_RGBA8I,NVN_FORMAT_RGBA16UI};
        const VkFormat physical[]={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UINT,VK_FORMAT_R8G8B8A8_SINT,VK_FORMAT_R16G16B16A16_UINT};
        const int cls[]={0,1,2,1};
        for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j){
            p_copy_t2t c=setup(formats[i],physical[i],physical[j]);
            dst.d.format=formats[j];c.dr.width=8;c.flags=1;
            copy_t2t(&c);
            if(cls[i]!=cls[j])assert(!copies&&!blits&&!create_calls&&!images[1].gpu_w&&red_calls==1);
            else assert(blits==1&&!copies&&!create_calls&&images[1].gpu_w&&last_filter==(cls[i]?VK_FILTER_NEAREST:VK_FILTER_LINEAR));
        }
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        c.sr.height=-1;copy_t2t(&c);assert(!copies&&!blits&&!images[1].gpu_w);
        c.sr.height=4;c.dr.height=-1;copy_t2t(&c);assert(!copies&&!blits&&!images[1].gpu_w);
        c.sr.height=c.dr.height=0;copy_t2t(&c);assert(copies==1&&last_copy.extent.height==1);
    }
    if (!strcmp(argv[1], "copy_region_bounds")) {
        p_copy_t2t failed=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        alias_sync_fail=1;
        copy_t2t(&failed);
        assert(alias_sync_calls==1&&!copies&&!blits&&!create_calls&&!images[1].gpu_w);
        alias_sync_fail=0;
        copy_t2t(&failed);
        assert(copies==1&&images[1].gpu_w);
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        c.sv.base_level=32;copy_t2t(&c);assert(!copies&&!blits);
        c.sv.base_level=1;c.sr.zoffset=4;copy_t2t(&c);assert(!copies&&!blits);
        c.sr.zoffset=1;c.sr.width=c.dr.width=INT32_MAX;
        copy_t2t(&c);
        assert(copies==1&&last_copy.extent.width==13);
    }
    if (!strcmp(argv[1], "depth_stencil_copy")) {
        p_copy_t2t c = setup(NVN_FORMAT_DEPTH24_STENCIL8, VK_FORMAT_D32_SFLOAT_S8_UINT,
                            VK_FORMAT_D32_SFLOAT_S8_UINT);
        images[0].nvn_format = images[1].nvn_format = NVN_FORMAT_DEPTH24_STENCIL8;
        images[0].aspect = images[1].aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        copy_t2t(&c);
        assert(copies == 2 && blits == 0);
        assert(last_copy.srcSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
        assert(last_copy.dstSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
        assert(last_stencil_copy.srcSubresource.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT);
        assert(last_stencil_copy.dstSubresource.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT);
        assert(last_stencil_copy.srcSubresource.baseArrayLayer == last_copy.srcSubresource.baseArrayLayer);
        assert(last_stencil_copy.dstSubresource.baseArrayLayer == last_copy.dstSubresource.baseArrayLayer);
    }
    if(!strcmp(argv[1],"memory")) for(int own=0;own<2;own++) {
        setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_R8G8B8A8_UNORM);dedicated=own;
        assert(transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,8,8));
        assert(pool_calls==1 && direct_allocs==0 && retired==!own && !destroyed);
        assert(bound_offset==(own?0:4096) && pooled_retired==!own && !direct_retired);
        if(own) {
            assert(transfer_cache_bytes==4096);
            // No idle retention budget: the temporary is reserved only
            // for the current submission and cannot be freed prematurely.
            executed_fence=1;transfer_image_trim();assert(!destroyed);
            done_fence=1;last_fence=1;transfer_image_trim();
            assert(destroyed==1&&freed_memories==1&&!transfer_cache_bytes);
        }
    }
    if(!strcmp(argv[1],"ordered_reuse")) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        dedicated=1;pressure=(dm_fg_pressure_report){1,16ull<<20};
        c.flags=4; // mirrored blit needs two distinct logical sRGB images
        copy_t2t(&c);
        assert(blits==1 && create_calls==2 && !retired);
        assert(transfer_cache[0].released && transfer_cache[1].released);
        assert(transfer_cache[0].image!=transfer_cache[1].image);
        copy_t2t(&c);
        assert(blits==2 && create_calls==2 && !retired && reused_barriers==2);
        assert(transfer_cache[0].released && transfer_cache[1].released);
        // New unretired fence cannot borrow the same scratch.
        last_fence=1;copy_t2t(&c);
        assert(blits==3 && create_calls==4);
    }
    if(!strcmp(argv[1],"memory_reuse")) {
        setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_R8G8B8A8_UNORM);
        dedicated=1; pressure=(dm_fg_pressure_report){1,16ull<<20};
        VkImage a=transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,8,8);
        VkImage b=transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,8,8);
        assert(a && b && a!=b && create_calls==2 && pool_calls==2 && !retired);
        last_fence=1;executed_fence=1;
        assert(!done_fence);
        assert(transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,8,8)==a);
        assert(create_calls==2 && pool_calls==2 && barriers==3 && reused_barriers==1);
        pressure.fresh=0;transfer_image_trim();
        assert(!destroyed&&transfer_cache_bytes==8192);
        done_fence=1;transfer_image_trim();
        assert(destroyed==1 && freed_memories==1 && transfer_cache_bytes==4096);
        last_fence=2;executed_fence=2;done_fence=2;transfer_image_trim();
        assert(destroyed==2 && freed_memories==2 && !transfer_cache_bytes);
    }
    if(!strcmp(argv[1],"memory_failure")) for(int failure=1;failure<=3;failure++) for(int path=0;path<3;path++) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,path==1?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_SRGB,path==1?VK_FORMAT_R8G8B8A8_SRGB:VK_FORMAT_R8G8B8A8_UNORM);
        fail_alloc=failure;if(path==0){images[0].samples=4;c.flags=DM_COPY_RESOLVE;c.sv.base_level=0;}else{c.dr.width=c.dr.height=8;}
        copy_t2t(&c);assert(!copies && !blits && !resolves && red_calls==1);
        assert(destroyed==(failure==2) && retired==(failure==3));
    }
    if(!strcmp(argv[1],"memory_failure")) for(int failure=1;failure<=3;failure++) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        fail_alloc=failure;fail_n=2;c.dr.width=c.dr.height=8;copy_t2t(&c);
        // The source staging copy may exist, but a failed second temporary must
        // not blit or write the destination; both allocated images retire safely.
        assert(copies==1 && last_copy_dst!=images[1].img && !blits && !resolves && red_calls==1);
        assert(destroyed==(failure==2) && retired==1+(failure==3));
    }
    const int fmt[]={NVN_FORMAT_RGBA8_SRGB,NVN_FORMAT_RGBX8_SRGB,NVN_FORMAT_BGRA8_SRGB,NVN_FORMAT_BGRX8_SRGB};
    const VkFormat srgb[]={VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_B8G8R8A8_SRGB}, unorm[]={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_B8G8R8A8_UNORM};
    if(!strcmp(argv[1],"sample_admission")) {
        for(int i=0;i<6;i++) {
            p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
            images[0].samples=4;c.sv.base_level=0;c.flags=DM_COPY_RESOLVE;
            switch(i) {
                case 0:images[0].samples=1;break;
                case 1:images[1].samples=4;break;
                case 2:images[0].aspect=images[1].aspect=VK_IMAGE_ASPECT_DEPTH_BIT;break;
                case 3:c.sv.base_level=1;break;
                case 4:c.flags|=4;break;
                case 5:c.dr.width=3;break;
            }
            copy_t2t(&c);assert(!copies&&!blits&&!resolves&&red_calls==1&&nimages==2);
        }
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        images[0].samples=4;copy_t2t(&c);assert(!copies&&!blits&&red_calls==1);
        images[1].samples=4;c.flags=4;copy_t2t(&c);assert(!copies&&!blits&&red_calls==2);
        c.flags=0;c.sv.base_level=c.dv.base_level=0;copy_t2t(&c);assert(copies==1&&!blits);
    }
    if(!strcmp(argv[1],"failed_stage_reuse")) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        dedicated=1;pressure=(dm_fg_pressure_report){1,16ull<<20};c.flags=4;
        fail_alloc=1;fail_n=2;copy_t2t(&c);
        assert(copies==1&&!blits&&create_calls==2&&red_calls==1);
        VkImage cached=transfer_cache[0].image;
        assert(cached&&transfer_cache[0].released);
        fail_alloc=0;copy_t2t(&c);
        assert(blits==1&&create_calls==3&&reused_barriers==1);
        assert(transfer_cache[0].image==cached&&transfer_cache[0].released&&transfer_cache[1].released);
    }
    if(!strcmp(argv[1],"resolve_invalid")) for(int invalid=0;invalid<3;invalid++) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_B8G8R8A8_UNORM);
        images[0].samples=4;c.flags=DM_COPY_RESOLVE;c.sv.base_level=0;
        if(invalid==0)dst.d.format=NVN_FORMAT_BGRA8_SRGB; // different logical families
        if(invalid==2) { // a depth resolve cannot use a color temporary or a format-changing raw copy
            src.d.format=NVN_FORMAT_DEPTH32F;dst.d.format=NVN_FORMAT_DEPTH16;
            images[0].fmt=VK_FORMAT_D32_SFLOAT;images[1].fmt=VK_FORMAT_D16_UNORM;
            images[0].aspect=images[1].aspect=VK_IMAGE_ASPECT_DEPTH_BIT;
        }
        copy_t2t(&c);assert(!copies && !resolves && !blits && !retired && nimages==2 && red_calls==1);
    }
    for(int f=0;f<4;f++) {
        if(!strcmp(argv[1],"copy")) for(int reverse=0;reverse<2;reverse++) {
            p_copy_t2t c=setup(fmt[f],reverse?unorm[f/2]:srgb[f/2],reverse?srgb[f/2]:unorm[f/2]);copy_t2t(&c);
            assert(copies==1 && !blits && !resolves && !retired);assert(last_copy.srcSubresource.mipLevel==1 && last_copy.srcSubresource.baseArrayLayer==1);
            assert(last_copy.dstSubresource.mipLevel==1 && last_copy.dstSubresource.baseArrayLayer==2);assert(last_copy.extent.width==4 && last_copy.extent.height==4);
        }
        if(!strcmp(argv[1],"resolve")) for(int shared=0;shared<2;shared++) {
            p_copy_t2t c=setup(fmt[f],srgb[f/2],shared?unorm[f/2]:srgb[f/2]);images[0].samples=4;c.sv.base_level=0;c.flags=DM_COPY_RESOLVE;copy_t2t(&c);
            assert(resolves==1 && !blits && copies==shared && retired==shared);assert(last_resolve_src==images[0].img && last_resolve.srcSubresource.baseArrayLayer==1);
            if(shared) {assert(last_resolve.dstSubresource.mipLevel==0 && last_resolve.dstSubresource.baseArrayLayer==0);assert(last_copy_src==last_resolve_dst && last_copy_dst==images[1].img);assert(last_copy.dstSubresource.mipLevel==1 && last_copy.dstSubresource.baseArrayLayer==2);assert(last_copy.dstOffset.x==3 && last_copy.dstOffset.y==4);}
        }
        if(!strcmp(argv[1],"clear_view")) for(int srgb_view=0;srgb_view<2;srgb_view++) {
            setup(fmt[f],srgb[f/2],unorm[f/2]);
            int linear=f<2?NVN_FORMAT_RGBA8:NVN_FORMAT_BGRA8;
            dst.d.format=srgb_view?linear:fmt[f];
            p_clear_tex c={.tex=&dst,.mask=15,.r={0,0,0,32,32,1},.c.f={0.5f,0.25f,0.75f,0.25f},.has_view=1,.view={.set_format=1,.format=srgb_view?fmt[f]:linear}};
            clear_tex(&c);assert(fabsf(last_clear.float32[0]-(srgb_view?0.73535698f:0.5f))<0.00001f && last_clear.float32[3]==0.25f);
            // A dormant view format must not override the texture's format.
            c.view.set_format=0;clear_tex(&c);assert(fabsf(last_clear.float32[0]-(srgb_view?0.5f:0.73535698f))<0.00001f);
            c.view.set_format=1;c.has_view=0;clear_tex(&c);assert(fabsf(last_clear.float32[0]-(srgb_view?0.5f:0.73535698f))<0.00001f);
        }
        if(!strcmp(argv[1],"clear")) for(int shared=0;shared<2;shared++) {
            setup(fmt[f],srgb[f/2],shared?unorm[f/2]:srgb[f/2]);
            p_clear_tex c={.tex=&dst,.mask=15,.r={0,0,0,32,32,1},.c.f={0.5f,0.0031308f,1.0f,0.25f}};clear_tex(&c);
            assert(fabsf(last_clear.float32[0]-(shared?0.73535698f:0.5f))<0.00001f);
            assert(fabsf(last_clear.float32[1]-(shared?0.04044994f:0.0031308f))<0.00001f);
            assert(fabsf(last_clear.float32[2]-1.0f)<0.00001f && last_clear.float32[3]==0.25f);
        }
        if(!strcmp(argv[1],"blit")) for(int mirror=0;mirror<2;mirror++) {
            p_copy_t2t c=setup(fmt[f],unorm[f/2],unorm[f/2]);if(mirror)c.flags=8;else c.dr.width=c.dr.height=8;copy_t2t(&c);
            assert(blits==1 && copies==2 && retired==2);assert(blit_src_fmt==srgb[f/2] && blit_dst_fmt==srgb[f/2]);
            if(mirror)assert(last_blit.dstOffsets[0].y>last_blit.dstOffsets[1].y);
            assert(last_copy.dstSubresource.baseArrayLayer==2 && last_copy.dstSubresource.mipLevel==1);
            c=setup(fmt[f],unorm[f/2],unorm[f/2]);dst.d.format=f<2?NVN_FORMAT_RGBA8:NVN_FORMAT_BGRA8;copy_t2t(&c);
            assert(blits==1 && copies==1 && retired==1);assert(blit_src_fmt==srgb[f/2] && blit_dst_fmt==unorm[f/2]);
            // A conversion over the exact same aliased region must still execute.
            c=setup(fmt[f],unorm[f/2],unorm[f/2]);dst.d.format=f<2?NVN_FORMAT_RGBA8:NVN_FORMAT_BGRA8;
            same_image=1;c.dr=c.sr;copy_t2t(&c);assert(blits==1 && copies==1 && retired==1);
        }
    }
    puts("texture transfer command contract passed");
}
