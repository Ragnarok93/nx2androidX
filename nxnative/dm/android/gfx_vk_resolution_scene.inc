// Pass-local raster targets. Keep the canonical images and all sampled views
// at guest resolution. This works for mapped virtual pools and suballocations
// without publishing a second owner or inferring a guest address. Each pass
// imports LOAD contents and exports its writes before any external consumer.
#include "gfx_vk_resolution_extent.h"
static int rs_scene_transfer_prepare(const nx_rs_raster *r);
static void rs_scene_transfer(VkCommandBuffer cb,VkImage src,VkImage dst,
                              VkImageAspectFlags aspect,VkOffset3D from,VkOffset3D to,unsigned bytes);
typedef struct {
    vk_rs_variant *v;
    VkImage original;
    uint64_t seq,epoch;
    VkImageAspectFlags valid_ds;
    VkImageUsageFlags usage;
    VkImageCreateFlags flags;
    VkFormat list[3],attachment;
    int fixed;
} rs_scene_slot;
static rs_scene_slot rs_scene_pool[18];
static rs_scene_slot *rs_scene_bound[9];
static unsigned rs_scene_percent;
static uint64_t rs_scene_epoch;
static int rs_scene_active;
static VkImageAspectFlags rs_scene_omitted,rs_scene_seeded;

// A stored full clear is the only guest depth/stencil sample that can be
// moved onto a different raster grid without changing comparisons. Keep
// bounded proof for native clear-only passes and live scale changes. Every
// writer changes content_seq. A collision just loses the optimization.
typedef struct {
    VkImage image;
    uint64_t seq;
    VkImageAspectFlags uniform;
    VkClearDepthStencilValue value;
} rs_scene_clear;
static rs_scene_clear rs_scene_clears[32];
static rs_scene_clear *rs_scene_stamp(const vkimg_t *im) {
    return &rs_scene_clears[((uint64_t)(uintptr_t)im->img * UINT64_C(0x9e3779b97f4a7c15))>>59];
}
static VkImageAspectFlags rs_scene_uniform(const vkimg_t *im) {
    const rs_scene_clear *p=rs_scene_stamp(im);
    return !im->novl && !im->plain_alias_incomplete && p->image==im->img &&
        p->seq && p->seq==im->content_seq ? p->uniform : 0;
}
// 'drawn' includes explicit clears. Folded full clears are tracked separately.
static VkImageAspectFlags rs_scene_publish_ds(vkimg_t *im,VkImageAspectFlags drawn) {
    VkImageAspectFlags cleared=(P_da.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
        (P_sa.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    VkImageAspectFlags stored=(P_da.storeOp==VK_ATTACHMENT_STORE_OP_STORE ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
        (P_sa.storeOp==VK_ATTACHMENT_STORE_OP_STORE ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    if (rs_scene_active) cleared&=~rs_scene_seeded; // private initialization is not a guest write
    VkImageAspectFlags writes=(drawn|cleared)&stored&im->aspect;
    if (!writes) return 0;
    VkImageAspectFlags uniform=rs_scene_uniform(im)&~writes;
    if (im->layers==1 && im->levels==1 &&
        ((rs_scene_active && rs_scene_bound[8]) ||
         (!im->rs_backing && P_ri.renderArea.extent.width==im->w && P_ri.renderArea.extent.height==im->h)))
        uniform|=cleared&writes&~drawn;
    VkClearDepthStencilValue value=rs_scene_stamp(im)->value;
    if (cleared&VK_IMAGE_ASPECT_DEPTH_BIT) value.depth=P_da.clearValue.depthStencil.depth;
    if (cleared&VK_IMAGE_ASPECT_STENCIL_BIT) value.stencil=P_sa.clearValue.depthStencil.stencil;
    vk_tex_note_content_write(im,VK_CONTENT_GPU);
    *rs_scene_stamp(im)=(rs_scene_clear){im->img,im->content_seq,uniform,value};
    return writes;
}

static void rs_scene_frame(unsigned percent,uint64_t epoch) {
    if (rs_scene_epoch==epoch && percent==rs_scene_percent) return;
    if (percent==100 && rs_scene_percent!=100) memset(rs_scene_clears,0,sizeof rs_scene_clears);
    for (unsigned i=0;i<18;i++) {
        rs_scene_slot *s=&rs_scene_pool[i];
        if (s->v && (percent!=rs_scene_percent || epoch-s->epoch>2)) {
            vk_rs_variant_retire(s->v);
            *s=(rs_scene_slot){0};
        }
    }
    rs_scene_percent=percent;
    rs_scene_epoch=epoch;
}
static int rs_scene_compatible(const rs_scene_slot *s,const vkimg_t *im,const nx_rs_raster *r) {
    const vk_rs_variant *v=s->v;
    return v && v->format==im->fmt && v->aspect==im->aspect &&
        v->physical_w==r->pw && v->physical_h==r->ph &&
        v->logical_w==im->w && v->logical_h==im->h &&
        s->usage==im->usage && s->flags==im->cflags && s->fixed==im->fixed_fmt &&
        s->list[0]==im->fmt2 && s->list[1]==im->fmt_cls[0] && s->list[2]==im->fmt_cls[1];
}
static int rs_scene_use_blit(VkFormat format) {
    VkFormatProperties fp=format_properties_cached(vkGetPhysicalDeviceFormatProperties,V.pd,format);
    const VkFormatFeatureFlags need=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT;
    return (fp.optimalTilingFeatures&need)==need;
}
static unsigned rs_scene_bytes(VkFormat format) {
    switch (format) {
    case VK_FORMAT_D16_UNORM:return 2;
    // Depth is copied as one opaque word. The stencil plane of a
    // combined format is transferred separately, one byte per pixel.
    case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
    case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_R32_SFLOAT:return 4;
    default:return 0;
    }
}
static int rs_scene_color_view(const vkimg_t *im,VkFormat view) {
    if (view==im->fmt) return 1;
    if (!(im->cflags&VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) ||
        (im->fixed_fmt && view!=im->fmt2 && view!=im->fmt_cls[0] && view!=im->fmt_cls[1])) return 0;
    // Canonical RGBA and BGRA storage can be shared by linear and sRGB views.
    VkFormat a=im->fmt,b=view;
    if (a>b) { a=view; b=im->fmt; }
    return (a==VK_FORMAT_R8G8B8A8_UNORM && b==VK_FORMAT_R8G8B8A8_SRGB) ||
           (a==VK_FORMAT_B8G8R8A8_UNORM && b==VK_FORMAT_B8G8R8A8_SRGB) ||
           (a==VK_FORMAT_A8B8G8R8_UNORM_PACK32 && b==VK_FORMAT_A8B8G8R8_SRGB_PACK32);
}
static int rs_scene_eligible(const vkimg_t *im,unsigned i,const nx_rs_raster *r) {
    const VkImageUsageFlags required=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|
        (i==8?VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    if (!im->img || im->rs_backing || im->bc_of || im->bc_draw || im->lin_mem ||
        im->layout!=VK_IMAGE_LAYOUT_GENERAL || (im->usage&required)!=required ||
        (im->target!=NVN_TEXTURE_TARGET_2D && im->target!=NVN_TEXTURE_TARGET_2D_ARRAY) ||
        im->samples!=1 || !im->levels ||
        im->layers!=1 || im->d!=1 || im->w!=r->lw || im->h!=r->lh ||
        (i==8 ? (im->aspect!=(VK_IMAGE_ASPECT_DEPTH_BIT |
            (P_ri.pStencilAttachment?VK_IMAGE_ASPECT_STENCIL_BIT:0)) || P_att[i].fmt!=im->fmt)
            : (im->aspect!=VK_IMAGE_ASPECT_COLOR_BIT || !rs_scene_color_view(im,P_att[i].fmt))) ||
        P_att[i].layers!=1 ||
        P_att[i].w!=im->w || P_att[i].h!=im->h) return 0;
    const vkfmt_t *f=vk_fmt(im->nvn_format);
    if (!f || f->is_int || f->compressed || f->dec) return 0;
    return 1;
}
static void rs_scene_blit(VkCommandBuffer cb,const vkimg_t *im,const vk_rs_variant *v,
                          VkImageAspectFlags aspect,int store) {
    VkImageSubresourceLayers sub={aspect,0,0,1};
    if (v->physical_w==im->w && v->physical_h==im->h) {
        VkImageCopy copy={sub,{0},sub,{0},{im->w,im->h,1}};
        vkCmdCopyImage(cb,store?v->image:im->img,VK_IMAGE_LAYOUT_GENERAL,
            store?im->img:v->image,VK_IMAGE_LAYOUT_GENERAL,1,&copy);
        return;
    }
    VkOffset3D native={(int32_t)im->w,(int32_t)im->h,1};
    VkOffset3D scaled={(int32_t)v->physical_w,(int32_t)v->physical_h,1};
    VkImageBlit region={sub,{{0,0,0},store?scaled:native},sub,{{0,0,0},store?native:scaled}};
    if (!rs_scene_use_blit(im->fmt)) {
        unsigned bytes=aspect==VK_IMAGE_ASPECT_STENCIL_BIT ? 1 : rs_scene_bytes(im->fmt);
        rs_scene_transfer(cb,store?v->image:im->img,store?im->img:v->image,aspect,
                          region.srcOffsets[1],region.dstOffsets[1],bytes);
        return;
    }
    // Keep G-buffer values and depth from the same sample. Linear filtering
    // would combine unrelated material IDs across triangle boundaries.
    vkCmdBlitImage(cb,store?v->image:im->img,VK_IMAGE_LAYOUT_GENERAL,
        store?im->img:v->image,VK_IMAGE_LAYOUT_GENERAL,1,&region,VK_FILTER_NEAREST);
}
static int rs_scene_current(const rs_scene_slot *s,const vkimg_t *im) {
    return s->original==im->img && s->seq && s->seq==im->content_seq &&
        !im->novl && !im->plain_alias_incomplete;
}
// Never let a draw-count heuristic move a depth comparison off the grid
// that rendered its producer. Normal eligibility checks still apply.
static int rs_scene_continues(const vkimg_t *im,VkImageAspectFlags required) {
    if (!im || !required) return 0;
    for (unsigned i=0;i<18;i++) {
        const rs_scene_slot *s=&rs_scene_pool[i];
        if ((s->valid_ds & required) && rs_scene_current(s,im)) return 1;
    }
    return 0;
}
static int rs_scene_bind(VkCommandBuffer cb,nx_rs_raster r,unsigned mask,VkImageAspectFlags required) {
    unsigned used=0;
    VkImageAspectFlags omitted=0,seeded=0;
    // Check Z first. Rejecting a native prepass must not allocate any
    // private color, change a view, or emit a partial transfer.
    for (int i=8;i>=0;i--) {
        rs_scene_bound[i]=NULL;
        if (!(mask&(1u<<i))) continue;
        const vkimg_t *im=P_att[i].im;
        int match=-1,free_slot=-1;
        for (int j=0;j<18;j++) {
            rs_scene_slot *s=&rs_scene_pool[j];
            if (used&(1u<<j)) continue;
            if (!s->v) { free_slot=j;continue; }
            if (!rs_scene_compatible(s,im,&r) || s->attachment!=P_att[i].fmt) continue;
            if (rs_scene_current(s,im)) { match=j;break; }
            // Two same-sized Z targets can alternate before the first is
            // loaded again. A color import is possible, a Z import isn't.
            if (i==8 && s->valid_ds && s->original!=im->img) continue;
            if (match<0 || s->original==im->img) match=j;
        }
        if (i==8) {
            // A previous depth prepass can be native, in another command
            // buffer, or at another scale. A nearest copy of a sloped
            // surface cannot reproduce its value at the new pixel centers.
            if (P_da.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD) omitted|=VK_IMAGE_ASPECT_DEPTH_BIT;
            if (P_sa.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD) omitted|=VK_IMAGE_ASPECT_STENCIL_BIT;
            omitted&=im->aspect;
            if (match>=0 && rs_scene_current(&rs_scene_pool[match],im))
                omitted&=~rs_scene_pool[match].valid_ds;
            seeded=omitted&rs_scene_uniform(im);
            omitted&=~seeded;
            if (omitted & required) return 0;
        }
        if (r.scale!=1.0f && !rs_scene_use_blit(im->fmt) &&
            (!rs_scene_bytes(im->fmt) || !rs_scene_transfer_prepare(&r))) return 0;
        if (match<0) {
            if (free_slot<0) return 0;
            vk_rs_variant *v=vk_rs_scene_view(im,r.pw,r.ph,P_att[i].fmt);
            if (!v) return 0;
            match=free_slot;
            rs_scene_pool[match]=(rs_scene_slot){.v=v,.epoch=rs_scene_epoch,
                .usage=im->usage,.flags=im->cflags,.fixed=im->fixed_fmt,.attachment=P_att[i].fmt,
                .list={im->fmt2,im->fmt_cls[0],im->fmt_cls[1]}};
        }
        used|=1u<<match;
        rs_scene_bound[i]=&rs_scene_pool[match];
    }
    vk_img_barrier_all(cb);
    for (unsigned i=0;i<9;i++) if (rs_scene_bound[i]) {
        rs_scene_slot *s=rs_scene_bound[i];
        vk_rs_variant *v=s->v;
        vkimg_t *im=P_att[i].im;
        VkRenderingAttachmentInfo *a=i==8?&P_da:&P_ca[i];
        if (v->layout==VK_IMAGE_LAYOUT_UNDEFINED) {
            VkImageMemoryBarrier b={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,NULL,0,
                VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_GENERAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,
                v->image,{v->aspect,0,1,0,1}};
            vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                0,0,NULL,0,NULL,1,&b);
            v->layout=VK_IMAGE_LAYOUT_GENERAL;
        }
        if (i==8) {
            // Preserve both planes on the original sample grid, or seed
            // a known clear in tile memory. Never resize a native Z load.
            if (im->aspect&VK_IMAGE_ASPECT_STENCIL_BIT) P_sa.imageView=v->view;
            if (omitted&VK_IMAGE_ASPECT_DEPTH_BIT) P_da.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            if (omitted&VK_IMAGE_ASPECT_STENCIL_BIT) P_sa.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            if (seeded&VK_IMAGE_ASPECT_DEPTH_BIT) {
                P_da.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
                P_da.clearValue.depthStencil.depth=rs_scene_stamp(im)->value.depth;
            }
            if (seeded&VK_IMAGE_ASPECT_STENCIL_BIT) {
                P_sa.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
                P_sa.clearValue.depthStencil.stencil=rs_scene_stamp(im)->value.stencil;
            }
        } else if (a->loadOp==VK_ATTACHMENT_LOAD_OP_LOAD && !rs_scene_current(s,im))
            rs_scene_blit(cb,im,v,VK_IMAGE_ASPECT_COLOR_BIT,0);
        s->seq=0;
        s->valid_ds=0;
        s->epoch=rs_scene_epoch;
        a->imageView=v->view;
        P_att[i].w=r.pw;P_att[i].h=r.ph;
    }
    vk_img_barrier_all(cb);
    P_ri.renderArea.extent=(VkExtent2D){r.pw,r.ph};
    rs_scene_omitted=omitted;
    rs_scene_seeded=seeded;
    rs_scene_active=1;
    return 1;
}
static int rs_scene_begin(VkCommandBuffer cb,VkImageAspectFlags required) {
    VkExtent2D e=P_ri.renderArea.extent;
    nx_rs_raster r;
    if (rs_scene_active || rs_scene_percent==100 || !P_ri.colorAttachmentCount ||
        P_ri.colorAttachmentCount>8 || !!P_ri.pDepthAttachment!=!!P_att[8].im ||
        (P_ri.pDepthAttachment && (!P_da.imageView || P_da.resolveImageView)) ||
        (P_ri.pStencilAttachment && (!P_ri.pDepthAttachment || P_sa.imageView!=P_da.imageView ||
            P_sa.resolveImageView || P_ri.pStencilAttachment!=&P_sa)) ||
        P_ri.layerCount!=1 || P_ri.renderArea.offset.x || P_ri.renderArea.offset.y ||
        e.width<180 || e.height<180 || (uint64_t)e.width*e.height<320u*180u ||
        !nx_rs_scene_extent(&r,e.width,e.height,rs_scene_percent,
            V.props.limits.maxFramebufferWidth,V.props.limits.maxFramebufferHeight)) return 0;
    unsigned mask=0;
    const vkimg_t *depth=P_att[8].im;
    if (depth && (depth->novl || depth->plain_alias_incomplete) &&
        ((required&depth->aspect) || P_da.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR ||
         P_sa.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR)) return 0;
    for (unsigned i=0;i<9;i++) {
        vkimg_t *im=P_att[i].im;
        if (i<8 && (i<P_ri.colorAttachmentCount ?
            (!!P_ca[i].imageView!=!!im || P_ca[i].resolveImageView!=VK_NULL_HANDLE) : im!=NULL)) return 0;
        if (!im) continue;
        if (!rs_scene_eligible(im,i,&r)) return 0;
        for (unsigned j=0;j<i;j++) if (P_att[j].im && P_att[j].im->img==im->img) return 0;
        mask|=1u<<i;
    }
    if (!(mask&255)) return 0;
    if (!rs_scene_bind(cb,r,mask,required)) return 0;
    g_rs_raster=r;
    g_rs_pass_scaled=1;
    return 1;
}

// Both terrain blend shaders read the previous contents of MRT 1, 3 and
// 7. Bind separate destinations even at unity scale. Sampling a live STORE
// attachment is not ordered by a barrier placed before the render pass.
static uint64_t terrain_feedback_key(uint64_t fs) {
    return fs==UINT64_C(0x119f184b373462f4) || fs==UINT64_C(0x2ddf627033c66410) ? fs : 0;
}
static int terrain_feedback_begin(VkCommandBuffer cb) {
    const unsigned mask=(1u<<1)|(1u<<3)|(1u<<7);
    VkExtent2D e=P_ri.renderArea.extent;
    nx_rs_raster r;
    if (rs_scene_active || P_ri.colorAttachmentCount!=8 || P_ri.layerCount!=1 ||
        P_ri.renderArea.offset.x || P_ri.renderArea.offset.y ||
        !nx_rs_raster_init(&r,e.width,e.height,e.width,e.height)) return 0;
    for (unsigned i=0;i<8;i++) if (mask&(1u<<i)) {
        const vkimg_t *im=P_att[i].im;
        VkFormat fmt=i==1 ? VK_FORMAT_R8G8B8A8_SRGB :
                     i==3 ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R32_SFLOAT;
        if (!im || im->fmt!=fmt || !P_ca[i].imageView || P_ca[i].resolveImageView ||
            P_ca[i].loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD || !rs_scene_eligible(im,i,&r)) return 0;
        for (unsigned j=0;j<8;j++)
            if (i!=j && P_att[j].im && P_att[j].im->img==im->img) return 0;
    }
    return rs_scene_bind(cb,r,mask,0);
}
static void rs_scene_end(VkCommandBuffer cb,unsigned colors,VkImageAspectFlags ds_writes) {
    vk_img_barrier_all(cb);
    for (unsigned i=0;i<9;i++) if (rs_scene_bound[i]) {
        rs_scene_slot *s=rs_scene_bound[i];
        const VkRenderingAttachmentInfo *a=i==8?&P_da:&P_ca[i];
        const vkimg_t *im=P_att[i].im;
        int store=a->storeOp==VK_ATTACHMENT_STORE_OP_STORE &&
            (i==8 ? (ds_writes&VK_IMAGE_ASPECT_DEPTH_BIT) : (colors&(1u<<i)));
        if (store)
            rs_scene_blit(cb,im,s->v,i==8?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT,1);
        if (i==8) {
            if ((ds_writes&VK_IMAGE_ASPECT_STENCIL_BIT) && P_sa.storeOp==VK_ATTACHMENT_STORE_OP_STORE)
                rs_scene_blit(cb,im,s->v,VK_IMAGE_ASPECT_STENCIL_BIT,1);
            s->original=im->img;
            s->seq=im->content_seq;
            s->valid_ds=im->aspect&~rs_scene_omitted;
            if (P_da.storeOp!=VK_ATTACHMENT_STORE_OP_STORE && P_da.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD)
                s->valid_ds&=~VK_IMAGE_ASPECT_DEPTH_BIT;
            if (P_sa.storeOp!=VK_ATTACHMENT_STORE_OP_STORE && P_sa.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD)
                s->valid_ds&=~VK_IMAGE_ASPECT_STENCIL_BIT;
            continue;
        }
        if (store || (a->loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
            (a->storeOp==VK_ATTACHMENT_STORE_OP_NONE ||
             (a->storeOp==VK_ATTACHMENT_STORE_OP_STORE && !(colors&(1u<<i)))))) {
            s->original=im->img;
            s->seq=im->content_seq;
        }
    }
    vk_img_barrier_all(cb);
    rs_scene_omitted=rs_scene_seeded=0;
    rs_scene_active=0;
}
