#ifndef GFX_VK_BC4_MASK_POLICY_H
#define GFX_VK_BC4_MASK_POLICY_H
#include <stdint.h>
#define VK_BC4_MASK_BUDGET (8u * 1024u * 1024u)
static inline int vk_bc4_mask_shape(uint32_t w,uint32_t h,uint32_t d,
        uint32_t layers,uint32_t levels,uint32_t samples,uint64_t bytes) {
    return w && h && w <= 256 && h <= 256 && d == 1 && layers == 1 &&
           levels == 1 && samples == 1 && bytes >= ((w+3u)/4u)*((h+3u)/4u)*8u && bytes <= 65536;
}
static inline int vk_bc4_mask_current(uint64_t content,uint64_t upload,
        int gpu_write,int alias,int pending) {
    return content && content == upload && !gpu_write && !alias && !pending;
}
#endif
