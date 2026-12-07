#pragma once
// Narrow opt-in format-converting raster path. Include after Vulkan/NVN types.
// Only native, full 2D color images are eligible; no partial-region filtering
// differences, view reinterpretation, overlapping pool ranges or scaled backing.
static inline int vk_direct_blit_rgba8(VkFormat f) {
    return f==VK_FORMAT_R8G8B8A8_UNORM || f==VK_FORMAT_R8G8B8A8_SRGB ||
           f==VK_FORMAT_B8G8R8A8_UNORM || f==VK_FORMAT_B8G8R8A8_SRGB;
}
static inline int vk_direct_blit_twin(VkFormat a,VkFormat b) {
    return (a==VK_FORMAT_R8G8B8A8_UNORM && b==VK_FORMAT_R8G8B8A8_SRGB) ||
           (a==VK_FORMAT_R8G8B8A8_SRGB && b==VK_FORMAT_R8G8B8A8_UNORM) ||
           (a==VK_FORMAT_B8G8R8A8_UNORM && b==VK_FORMAT_B8G8R8A8_SRGB) ||
           (a==VK_FORMAT_B8G8R8A8_SRGB && b==VK_FORMAT_B8G8R8A8_UNORM);
}
static inline int vk_direct_blit_image(const vkimg_t *i,VkFormat f,VkImageUsageFlags usage) {
    return i && i->img && i->w && i->h && i->d==1 && i->levels==1 && i->layers==1 &&
        i->samples==1 && i->vtype==VK_IMAGE_VIEW_TYPE_2D && i->aspect==VK_IMAGE_ASPECT_COLOR_BIT &&
        (i->usage&usage)==usage && !i->novl && !i->plain_alias_layout.bpb && !i->rs_backing &&
        !i->present_backing && !i->bc_of && !i->bc_draw &&
        (i->fmt==f || ((i->cflags&VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) &&
            vk_direct_blit_twin(i->fmt,f) && (!i->fixed_fmt || i->fmt2==f)));
}
static inline int vk_direct_blit_admit(const vkimg_t *s,const vkimg_t *d,
        const vkfmt_t *sf,const vkfmt_t *df,const p_copy_t2t *c) {
    if (!s || !d || !sf || !df || !c || s==d || s->img==d->img ||
        (c->flags&~15u) || c->has_sv || c->has_dv ||
        sf->compressed || sf->dec || sf->is_int || sf->depth || sf->stencil ||
        df->compressed || df->dec || df->is_int || df->depth || df->stencil ||
        (sf->vk!=VK_FORMAT_B10G11R11_UFLOAT_PACK32 && !vk_direct_blit_rgba8(sf->vk)) ||
        !vk_direct_blit_rgba8(df->vk) ||
        (s->fmt==sf->vk && d->fmt==df->vk) ||
        !vk_direct_blit_image(s,sf->vk,VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !vk_direct_blit_image(d,df->vk,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return 0;
    if (s->pool && s->pool==d->pool &&
        (s->off<0 || d->off<0 || s->size<=0 || d->size<=0 ||
         (s->off>=d->off ? (uint64_t)(s->off-d->off)<(uint64_t)d->size :
                            (uint64_t)(d->off-s->off)<(uint64_t)s->size))) return 0;
    return !c->sr.xoffset && !c->sr.yoffset && !c->sr.zoffset &&
        !c->dr.xoffset && !c->dr.yoffset && !c->dr.zoffset &&
        c->sr.depth==1 && c->dr.depth==1 &&
        c->sr.width>0 && c->sr.height>0 && c->dr.width>0 && c->dr.height>0 &&
        (uint32_t)c->sr.width==s->w && (uint32_t)c->sr.height==s->h &&
        (uint32_t)c->dr.width==d->w && (uint32_t)c->dr.height==d->h;
}
