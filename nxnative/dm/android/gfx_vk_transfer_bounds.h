#pragma once
#include <stdint.h>

// Reject invalid offsets before converting signed guest coordinates to Vulkan's
// unsigned layer indices. UINT32_MAX cannot be a valid base array layer.
static inline uint32_t dm_transfer_layer(uint32_t base,int z,int layered) {
    if (!layered) return base;
    if (z<0 || (uint32_t)z>UINT32_MAX-base) return UINT32_MAX;
    return base+(uint32_t)z;
}
static inline int dm_transfer_subresource(uint32_t levels,uint32_t layers,uint32_t mip,uint32_t base,uint32_t count) {
    return mip<32 && mip<levels && base<layers && count && count<=layers-base;
}
static inline int dm_transfer_axis(uint32_t dim,int32_t off,uint32_t n) {
    return off>=0 && (uint32_t)off<dim && n && n<=dim-(uint32_t)off;
}
// Convert byte strides to Vulkan texel strides without truncating block
// fractions or overflowing the uint32_t row/image-height fields.
static inline int dm_transfer_pitch(uint32_t width,unsigned bw,unsigned bh,unsigned bytes,
        int64_t row,int64_t image,uint32_t *rl,uint32_t *ih) {
    if (!width || !bw || !bh || !bytes || row<0 || image<0) return 0;
    uint64_t cols=((uint64_t)width+bw-1)/bw;
    if (cols>UINT64_MAX/bytes) return 0;
    uint64_t pitch=cols*bytes;
    *rl=*ih=0;
    if (row) {
        if ((uint64_t)row<pitch || row%bytes || (uint64_t)row/bytes>UINT32_MAX/bw) return 0;
        pitch=(uint64_t)row;
        *rl=(uint32_t)(pitch/bytes)*bw;
    }
    if (image) {
        if ((uint64_t)image%pitch || (uint64_t)image/pitch>UINT32_MAX/bh) return 0;
        *ih=(uint32_t)((uint64_t)image/pitch)*bh;
    }
    return 1;
}
