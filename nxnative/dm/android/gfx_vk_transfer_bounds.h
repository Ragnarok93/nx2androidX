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
// A 2D attachment view of a compatible volume addresses slices of the
// selected mip, unlike a transfer subresource which has one array layer.
static inline int dm_transfer_attachment_range(uint32_t levels,uint32_t layers,uint32_t depth,uint32_t mip,uint32_t base,uint32_t count,int volume) {
    if (mip>=32 || mip>=levels) return 0;
    uint32_t limit=layers;
    if (volume) {limit=depth>>mip;if (!limit) limit=1;}
    return base<limit && count && count<=limit-base;
}
// 0: invalid/no-op, 1: complete mip (all channels), 2: scoped clear.
static inline int dm_transfer_clear_mode(uint32_t w,uint32_t h,uint32_t d,int32_t x,int32_t y,int32_t z,
        uint32_t nx,uint32_t ny,uint32_t nz,unsigned mask) {
    if (!(mask&15u) || !dm_transfer_axis(w,x,nx) || !dm_transfer_axis(h,y,ny) || !dm_transfer_axis(d,z,nz)) return 0;
    return !x && !y && !z && nx==w && ny==h && nz==d && (mask&15u)==15u ? 1 : 2;
}
// Promote a mask covering all physically present channels to a full clear.
static inline unsigned dm_transfer_clear_mask(unsigned mask,unsigned present) {
    unsigned selected=mask&present&15u;
    return selected && selected==(present&15u)?15u:selected;
}
// Depth/stencil ClearTexture currently admits the established full-mask
// convention only. Vulkan depth/stencil aspect bits are 2 and 4.
static inline int dm_depth_clear_mode(unsigned mask,int geometry,unsigned aspects) {
    return (mask&15)==15 && aspects && !(aspects&~6u) ? geometry:0;
}
// Vulkan blits must stay in the same numeric class: non-integer,
// unsigned integer, or signed integer. Raw compatible copies are separate.
static inline int dm_transfer_blit_numeric(int si,int ss,int di,int ds) {
    return !!si==!!di && (!si || !!ss==!!ds);
}
// Native compressed copies require aligned origins and complete blocks,
// except for a partial block that reaches the corresponding mip edge.
static inline int dm_transfer_block_axis(uint32_t dim,int32_t off,uint32_t n,unsigned block) {
    return block && dm_transfer_axis(dim,off,n) && (uint32_t)off%block==0 &&
        (n%block==0 || n==dim-(uint32_t)off);
}
// Caller has validated base + count and index < count.
static inline uint32_t dm_transfer_reverse_layer(uint32_t base,uint32_t count,uint32_t index) {
    return base+(count-1-index);
}
// For distinct bases, each chunk is internally disjoint. A right shift
// consumes the remaining suffix; a left shift consumes the next prefix
// (the caller adds the already-consumed offset).
static inline uint32_t dm_transfer_layer_chunk(uint32_t src,uint32_t dst,uint32_t remaining,uint32_t *start) {
    uint32_t delta=src<dst?dst-src:src-dst;
    uint32_t n=remaining<delta?remaining:delta;
    *start=dst>src?remaining-n:0;
    return n;
}
// Compare half-open intervals without 32-bit endpoint wrap.
static inline int dm_transfer_overlap(uint32_t a,uint32_t an,uint32_t b,uint32_t bn) {
    return an && bn && (uint64_t)a+an>b && (uint64_t)b+bn>a;
}
// The guest's third coordinate selects array layers or volume slices.
static inline int dm_transfer_z(uint32_t layers,uint32_t mip_depth,uint32_t base,int32_t z,int32_t n,
        uint32_t *count,int32_t *offset,uint32_t *depth) {
    if (n<0 || z<0 || base>=layers) return 0;
    uint32_t extent=n?(uint32_t)n:1;
    *count=layers>1?extent:1;
    *offset=layers>1?0:z;
    *depth=layers>1?1:extent;
    return *count<=layers-base && dm_transfer_axis(mip_depth,*offset,*depth);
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
