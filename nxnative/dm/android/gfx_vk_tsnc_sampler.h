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
