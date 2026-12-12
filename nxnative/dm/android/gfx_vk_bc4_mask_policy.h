#ifndef GFX_VK_BC4_MASK_POLICY_H
#define GFX_VK_BC4_MASK_POLICY_H
#include <stdint.h>
#define VK_BC4_MASK_BUDGET (8u * 1024u * 1024u)
static inline int vk_bc4_mask_shape(uint32_t w,uint32_t h,uint32_t d,
        uint32_t layers,uint32_t levels,uint32_t samples,uint64_t bytes) {
    return w && h && w <= 256 && h <= 256 && d == 1 && layers == 1 &&
           levels == 1 && samples == 1 && bytes >= ((w+3u)/4u)*((h+3u)/4u)*8u && bytes <= 65536;
}
// Scope to the observed small CPU-owned 2D shader inputs. The mip chain
// must be complete; no array, volume, oversized or partial view.
static inline int vk_bc_mask_input_shape(unsigned format,uint32_t w,uint32_t h,uint32_t d,
        uint32_t layers,uint32_t levels,uint32_t samples,uint64_t bytes) {
    if (format==0x49 && vk_bc4_mask_shape(w,h,d,layers,levels,samples,bytes)) return 1;
    if (d!=1 || layers!=1 || samples!=1 || !w || !h || bytes>65536) return 0;
    if (format==0x4b && levels==1 && w<=128 && h<=128)
        return bytes>=((w+3u)/4u)*((h+3u)/4u)*16u;
    if (format!=0x49 || w!=32 || h!=32 || levels!=6) return 0;
    uint64_t needed=0;
    for (unsigned lv=0;lv<levels;lv++) {
        uint32_t x=w>>lv,y=h>>lv;
        needed+=((x+3u)/4u)*((y+3u)/4u)*8u;
    }
    return bytes>=needed;
}
static inline int vk_bc4_mask_current(uint64_t content,uint64_t upload,
        int gpu_write,int alias,int pending) {
    return content && content == upload && !gpu_write && !alias && !pending;
}
#endif
