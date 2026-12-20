// Full-capture only. Validate the current guest bytes against a complete
// upload. Never return pointers into the pool or write texture data to disk.
#include "gfx_vk_tsnc_sampler.h"
int vk_tsnc_snapshot(const tex_t *t,uint64_t hash,const void *span,uint64_t stamp,
                     VkFormat format,VkComponentMapping swizzle) {
    if (!t || !t->mem || !span || t->d.target!=NVN_TEXTURE_TARGET_2D ||
        t->d.levels<2 || t->d.levels>15 || !t->d.width || !t->d.height ||
        t->d.width>16384 || t->d.height>16384 || t->L.layers!=1 ||
        !t->L.size || t->L.size>(8u<<20) || t->d.stride || t->d.samples>1 ||
        (t->d.flags&(NVN_TEXTURE_FLAGS_IMAGE|NVN_TEXTURE_FLAGS_SPARSE|
                    NVN_TEXTURE_FLAGS_LINEAR|NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) return 0;
    nvn_texlayout layout;
    nvn_tex_layout(&t->d,&layout);
    const vkfmt_t *fmt=vk_fmt(t->d.format);
    if (layout.size!=t->L.size || layout.layers!=1 || !fmt || fmt->vk!=format ||
        !fmt->compressed || fmt->dec || nvn_dirty_since_span(span,t->mem,t->L.size,stamp)) return 0;
    nx_tsnc_bundle shape={0};
    nx_tsnc_surface *source=&shape.latent[0];
    source->count=t->d.levels;
    source->mip[0].width=t->d.width;
    source->mip[0].height=t->d.height;
    VkImageViewCreateInfo view={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .format=format,.viewType=VK_IMAGE_VIEW_TYPE_2D,.components=swizzle,
        .subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,t->d.levels,0,1}};
    uint32_t mapping;
    unsigned gamma;
    int ok=nx_tsnc_view(&view,&shape,NULL,&mapping,&gamma);
    if (!ok && (format==VK_FORMAT_BC1_RGBA_UNORM_BLOCK || format==VK_FORMAT_BC1_RGBA_SRGB_BLOCK)
        && layout.bpb==8) {
        uint8_t *blocks=malloc(layout.size);
        if (!blocks) return 0;
        size_t pos=0;
        unsigned w=t->d.width,h=t->d.height;
        for (unsigned k=0;k<t->d.levels;k++) {
            unsigned pitch=((w+3)/4)*8,bytes=pitch*((h+3)/4);
            if (bytes>layout.size-pos || nvn_deswizzle(&t->d,k,0,t->mem,blocks+pos,pitch)) break;
            source->mip[k]=(nx_tsnc_mip){blocks+pos,w,h,bytes};
            pos+=bytes;
            w=w>1 ? w/2 : 1;
            h=h>1 ? h/2 : 1;
        }
        ok=nx_tsnc_view(&view,&shape,source,&mapping,&gamma);
        free(blocks);
    }
    return ok && pkg_hash(t->mem,t->L.size)==hash &&
        !nvn_dirty_since_span(span,t->mem,t->L.size,stamp);
}
