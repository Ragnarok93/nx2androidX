// Convert the final Vulkan sampler state, after runtime overrides. Require
// equivalent filtering and addressing across the three co-sampled maps.
// Unsupported modes must keep using native descriptors.
#pragma once
#include "gfx_vk_tsnc_filter.h"

static inline int nx_tsnc_wrap(VkSamplerAddressMode mode) {
    switch (mode) {
    case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE: return 0;
    case VK_SAMPLER_ADDRESS_MODE_REPEAT: return 1;
    case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT: return 2;
    default: return -1;
    }
}

static inline int nx_tsnc_sampler(const VkSamplerCreateInfo ci[3],unsigned srgb,nx_tsnc_request *out) {
    if (!ci || !out || srgb>7) return 0;
    for (unsigned i=0;i<3;i++) {
        const VkSamplerCreateInfo *s=ci+i;
        if (s->sType!=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO || s->flags || s->pNext ||
            s->anisotropyEnable || s->compareEnable || s->unnormalizedCoordinates ||
            (s->magFilter!=VK_FILTER_LINEAR && s->magFilter!=VK_FILTER_NEAREST) ||
            (s->minFilter!=VK_FILTER_LINEAR && s->minFilter!=VK_FILTER_NEAREST) ||
            (s->mipmapMode!=VK_SAMPLER_MIPMAP_MODE_LINEAR && s->mipmapMode!=VK_SAMPLER_MIPMAP_MODE_NEAREST) ||
            !isfinite(s->mipLodBias) || !isfinite(s->minLod) || !isfinite(s->maxLod) ||
            s->maxLod<s->minLod || s->magFilter!=ci->magFilter || s->minFilter!=ci->minFilter ||
            s->mipmapMode!=ci->mipmapMode || s->addressModeU!=ci->addressModeU ||
            s->addressModeV!=ci->addressModeV || s->mipLodBias!=ci->mipLodBias ||
            s->minLod!=ci->minLod || s->maxLod!=ci->maxLod) return 0;
    }
    int u=nx_tsnc_wrap(ci->addressModeU),v=nx_tsnc_wrap(ci->addressModeV);
    if (u<0 || v<0) return 0;
    out->q.flags=(float)((ci->minFilter==VK_FILTER_LINEAR) |
        ((ci->mipmapMode==VK_SAMPLER_MIPMAP_MODE_LINEAR)<<1) | (u<<2) | (v<<4) |
        (srgb<<6) | (ci->magFilter==VK_FILTER_LINEAR ? NX_TSNC_MAG_LINEAR : 0));
    out->bias=ci->mipLodBias;
    out->min_lod=ci->minLod;
    out->max_lod=ci->maxLod;
    return 1;
}

// Check all valid texels, including mip tails, in a current snapshot of
// deswizzled native BC1 blocks. Padding outside an NPOT edge is not sampled.
static inline int nx_tsnc_opaque_bc1(const nx_tsnc_surface *source,unsigned levels,
                                     unsigned width,unsigned height) {
    if (!source || !levels || levels>15 || source->count!=levels ||
        !width || !height || width>16384 || height>16384) return 0;
    for (unsigned k=0;k<levels;k++) {
        const nx_tsnc_mip *m=source->mip+k;
        unsigned cols=(width+3)/4,rows=(height+3)/4;
        if (!m->data || m->width!=width || m->height!=height || m->size!=cols*rows*8 ||
            (width==1 && height==1 && k+1<levels)) return 0;
        for (unsigned y=0;y<rows;y++) for (unsigned x=0;x<cols;x++) {
            const uint8_t *block=m->data+8*(y*cols+x);
            uint32_t endpoints=nx_tsnc_u32(block);
            if ((endpoints&65535)>(endpoints>>16)) continue;
            uint32_t indices=nx_tsnc_u32(block+4);
            uint32_t alpha=indices&(indices>>1)&0x55555555u;
            if (!alpha) continue;
            for (unsigned j=0;j<4 && 4*y+j<height;j++)
                for (unsigned i=0;i<4 && 4*x+i<width;i++)
                    if (alpha&(1u<<(8*j+2*i))) return 0;
        }
        width=width>1 ? width/2 : 1;
        height=height>1 ? height/2 : 1;
    }
    return 1;
}

// Resolve identity and missing components before encoding each output as
// a three-bit selector: R, G, B, ZERO or ONE. BC1 RGBA can carry punch-
// through alpha. Its A selector requires independent proof of opacity.
static inline int nx_tsnc_view(const VkImageViewCreateInfo *v,const nx_tsnc_bundle *bundle,
                                const nx_tsnc_surface *source,
                                uint32_t *mapping,unsigned *srgb) {
    if (!bundle) return 0;
    const nx_tsnc_surface *base=bundle->latent;
    unsigned levels=base->count;
    if (!v || !mapping || !srgb || !levels || v->sType!=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO ||
        v->pNext || v->flags || v->viewType!=VK_IMAGE_VIEW_TYPE_2D ||
        v->subresourceRange.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT ||
        v->subresourceRange.baseMipLevel || v->subresourceRange.levelCount!=levels ||
        v->subresourceRange.baseArrayLayer || v->subresourceRange.layerCount!=1) return 0;
    unsigned channels=3,alpha=0,gamma=0;
    switch (v->format) {
    case VK_FORMAT_BC4_UNORM_BLOCK: channels=1; break;
    case VK_FORMAT_BC5_UNORM_BLOCK: channels=2; break;
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK: break;
    case VK_FORMAT_BC1_RGB_SRGB_BLOCK: gamma=1; break;
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: alpha=1; break;
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: alpha=gamma=1; break;
    default: return 0;
    }
    VkComponentSwizzle sw[]={v->components.r,v->components.g,v->components.b,v->components.a};
    uint32_t code=0;
    for (unsigned c=0;c<4;c++) {
        unsigned src;
        if (sw[c]==VK_COMPONENT_SWIZZLE_ZERO) src=3;
        else if (sw[c]==VK_COMPONENT_SWIZZLE_ONE) src=4;
        else {
            if (sw[c]==VK_COMPONENT_SWIZZLE_IDENTITY) src=c;
            else if (sw[c]>=VK_COMPONENT_SWIZZLE_R && sw[c]<=VK_COMPONENT_SWIZZLE_A)
                src=sw[c]-VK_COMPONENT_SWIZZLE_R;
            else return 0;
            if (src==3) {
                if (alpha && !nx_tsnc_opaque_bc1(source,levels,base->mip[0].width,base->mip[0].height)) return 0;
                alpha=0;
                src=4;
            } else if (src>=channels) src=3;
        }
        code|=src<<(3*c);
    }
    *mapping=code;
    *srgb=gamma;
    return 1;
}
