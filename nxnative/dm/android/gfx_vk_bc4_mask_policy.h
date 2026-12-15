#ifndef GFX_VK_BC4_MASK_POLICY_H
#define GFX_VK_BC4_MASK_POLICY_H
#include <stdint.h>
// Independent allowance for one 16 MB RGBA8 shadow input plus image alignment.
#define VK_BC1_SHADOW_BUDGET (18u * 1024u * 1024u)
#define VK_BC4_MASK_BUDGET (8u * 1024u * 1024u)
static inline int vk_bc4_mask_shape(uint32_t w,uint32_t h,uint32_t d,
        uint32_t layers,uint32_t levels,uint32_t samples,uint64_t bytes) {
    return w && h && w <= 256 && h <= 256 && d == 1 && layers == 1 &&
           levels == 1 && samples == 1 && bytes >= ((w+3u)/4u)*((h+3u)/4u)*8u && bytes <= 65536;
}
// BOTW samples replicated BC4 in both shadow resolve and deferred lighting.
// Require the captured square extents and their complete mip chains.
#define VK_BC_MASK_MAX_LEVELS 11u
static inline int vk_bc4_lighting_chain(uint32_t w,uint32_t h,uint32_t levels) {
    return w==h && ((w==32 && levels==6) || (w==64 && levels==7) ||
                   (w==1024 && levels==11));
}
// Scope to the observed CPU-owned 2D shader inputs. The mip chain
// must be complete; no array, volume, oversized or partial view.
static inline int vk_bc_mask_input_shape(unsigned format,uint32_t w,uint32_t h,uint32_t d,
        uint32_t layers,uint32_t levels,uint32_t samples,uint64_t bytes) {
    if (format==0x49 && vk_bc4_mask_shape(w,h,d,layers,levels,samples,bytes)) return 1;
    if (levels>VK_BC_MASK_MAX_LEVELS || d!=1 || layers!=1 || samples!=1 || !w || !h || !levels) return 0;
    // Both levels of the BC1 RGBA input shared by shadow resolve and lighting.
    // Its padded guest layout has 63 x 512 and 32 x 256 rows of 64-byte units.
    if (format==0x42) return w==2000 && h==1600 && levels==2 && bytes==2588672u;
    unsigned blockbytes;
    if (format==0x4b && w<=256 && h<=256 && levels<=9 && bytes<=131072) blockbytes=16;
    else if (format==0x49 && vk_bc4_lighting_chain(w,h,levels) &&
             bytes<=(w==1024 ? 701440u : 65536u)) blockbytes=8;
    else return 0;
    unsigned maxlevels=1;
    for (uint32_t x=w>h?w:h;x>1;x>>=1) ++maxlevels;
    if (levels>maxlevels) return 0;
    uint64_t needed=0;
    for (unsigned lv=0;lv<levels;lv++) {
        uint32_t x=w>>lv,y=h>>lv;
        if (!x) x=1;
        if (!y) y=1;
        needed+=((x+3u)/4u)*((y+3u)/4u)*blockbytes;
    }
    return bytes>=needed;
}
// Dirty protection is page-granular, so adjacent textures can make an
// unchanged mask appear dirty. The exact uploaded storage hash, not that
// page flag, determines whether an immutable CPU sample is still valid.
static inline int vk_bc_mask_bytes_current(uint64_t uploaded,uint64_t snapshot,uint64_t current) {
    return uploaded==snapshot && snapshot==current;
}
static inline int vk_bc4_mask_current(uint64_t content,uint64_t upload,
        int gpu_write,int alias,int pending) {
    return content && content == upload && !gpu_write && !alias && !pending;
}
#endif
