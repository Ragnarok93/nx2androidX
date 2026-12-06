//     (x%64/32)·256 + (y%8/2)·64 + (x%32/16)·32 + (y%2)·16 + x%16
// Tegra X1 block-linear layout (public descriptions: deko3d / Ryujinx BlockLinearLayout):
//   GOB = 64 bytes × 8 rows = 512 bytes; offset of (x byte, y row) within a GOB =
//     (x%64/32)·256 + (y%8/2)·64 + (x%32/16)·32 + (y%2)·16 + x%16
//   block = 1 GOB wide × 2^tileH GOBs high × 2^tileD GOBs deep, ordered y first then z within a block; blocks fill the level in x → y → z row-major order.
// Level / layer start offsets and the actual block height and block depth of this level come from nvn_tex.c; here we only do intra-level addressing and copying.
#include "nvn_deswizzle.h"
#include <string.h>

static uint32_t gob_off(uint32_t x, uint32_t y) {
    return (x % 64 / 32) * 256 + (y % 8 / 2) * 64 + (x % 32 / 16) * 32 + (y % 2) * 16 + x % 16;
}

uint64_t nvn_bl_offset(uint32_t x, uint32_t y, uint32_t z, uint32_t row_bytes, uint32_t rows, unsigned th, unsigned td) {
    uint32_t bh = 1u << th, bd = 1u << td;
    uint64_t gobs_x = (row_bytes + 63) / 64, blocks_y = (rows + 8 * bh - 1) / (8 * bh);
    uint64_t block = 512ull * bh * bd;                                  // bytes in one block
    return (z / bd) * gobs_x * blocks_y * block                        // which block layer (along depth)
         + (y / (8 * bh)) * gobs_x * block                             // which block row
         + (x / 64) * block                                            // which block column
         + ((z % bd) * bh + (y % (8 * bh)) / 8) * 512ull               // which GOB within the block
         + gob_off(x, y);
}

static uint32_t mip(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }

// Geometry of this level: width-in-blocks byte count, block row count, slice count, and where this level and layer starts in storage; returns -1 for unsupported textures
int nvn_deswizzle_geom(const nvn_texdesc *d, unsigned level, unsigned layer,
                       uint32_t *row_bytes, uint32_t *rows, uint32_t *slices, uint64_t *base, unsigned *th, unsigned *td, uint32_t *bpb) {
    if (d->target == 5 || d->target == 6 || d->target == 10 || (d->flags & 0x10) || d->samples > 1) return -1;   // MS / BUFFER / LINEAR
    int bw, bh; *bpb = (uint32_t)nvn_fmt_bpb(d->format, &bw, &bh);
    if (!*bpb || level >= (d->levels ? d->levels : 1)) return -1;
    nvn_texlayout L; nvn_tex_layout(d, &L);
    if (layer >= L.layers) return -1;
    int one_d = d->target == 0 || d->target == 3;
    uint32_t w = mip(d->width, level), h = one_d ? 1 : mip(d->height, level);
    *slices = d->target == 2 ? mip(d->depth ? d->depth : 1, level) : 1;
    *row_bytes = (w + bw - 1) / bw * *bpb; *rows = (h + bh - 1) / bh;
    *base = (uint64_t)layer * L.layer_size + nvn_tex_level_offset(d, level);
    nvn_tex_level_tiles(d, level, th, td);
    return 0;
}

// The pair path only runs for disjoint storage. Fixed-size copies allow
// AArch64 compilers to generate paired NEON loads and stores.
static inline void gob_decode_pair(uint8_t *restrict l,size_t pitch,const uint8_t *restrict q) {
    uint8_t *m=l+pitch;
    memcpy(l,q,16); memcpy(l+16,q+32,16); memcpy(l+32,q+256,16); memcpy(l+48,q+288,16);
    memcpy(m,q+16,16); memcpy(m+16,q+48,16); memcpy(m+32,q+272,16); memcpy(m+48,q+304,16);
}
static inline void gob_encode_pair(uint8_t *restrict q,const uint8_t *restrict l,size_t pitch) {
    const uint8_t *m=l+pitch;
    memcpy(q,l,16); memcpy(q+16,m,16); memcpy(q+32,l+16,16); memcpy(q+48,m+16,16);
    memcpy(q+256,l+32,16); memcpy(q+272,m+32,16); memcpy(q+288,l+48,16); memcpy(q+304,m+48,16);
}
static int gob_storage_disjoint(const uint8_t *bl,const uint8_t *lin,size_t pitch,
        uint32_t rows,uint32_t slices,uint32_t lb,unsigned th,unsigned td) {
    // Conservative padded block footprint; overflow disables the fast path.
    uint64_t bh=8ull<<th,bd=1ull<<td;
    uint64_t blocks_x=((uint64_t)lb+63)/64,blocks_y=((uint64_t)rows+bh-1)/bh;
    uint64_t blocks_z=((uint64_t)slices+bd-1)/bd,block=512ull<<(th+td);
    if (!blocks_x || !blocks_y || !blocks_z || blocks_x>UINT64_MAX/blocks_y) return 0;
    uint64_t bytes=blocks_x*blocks_y;
    if (bytes>UINT64_MAX/blocks_z) return 0;
    bytes*=blocks_z;
    if (bytes>UINT64_MAX/block || (uint64_t)rows*slices>SIZE_MAX/pitch) return 0;
    bytes*=block;
    uintptr_t a=(uintptr_t)bl,b=(uintptr_t)lin;
    size_t linear=(size_t)rows*slices*pitch;
    return a<b ? bytes<=b-a : a>b && linear<=a-b;
}
static inline void gob_tail(uint8_t *p, uint8_t *l, uint32_t tail, int to_linear) {
    // Full 16-byte segments can use vector loads/stores even in the final
    // partial GOB. Only the last incomplete segment needs a variable copy.
    if (tail < 16) {
        if (to_linear) memcpy(l,p,tail); else memcpy(p,l,tail);
        return;
    }
    if (to_linear) memcpy(l,p,16); else memcpy(p,l,16);
    if (tail == 16) return;
    if (tail < 32) {
        if (to_linear) memcpy(l+16,p+32,tail-16); else memcpy(p+32,l+16,tail-16);
        return;
    }
    if (to_linear) memcpy(l+16,p+32,16); else memcpy(p+32,l+16,16);
    if (tail == 32) return;
    if (tail < 48) {
        if (to_linear) memcpy(l+32,p+256,tail-32); else memcpy(p+256,l+32,tail-32);
        return;
    }
    if (to_linear) memcpy(l+32,p+256,16); else memcpy(p+256,l+32,16);
    if (tail > 48) {
        if (to_linear) memcpy(l+48,p+288,tail-48); else memcpy(p+288,l+48,tail-48);
    }
}
static void move_rows(uint8_t *bl,uint8_t *lin,size_t pitch,uint32_t row_bytes,uint32_t rows,uint32_t slices,uint32_t lb,unsigned th,unsigned td,int to_linear) {
    const uint64_t block = 512ull << (th + td);
    const uint32_t full = row_bytes & ~63u;
    const int paired = full && rows>=2 && pitch && gob_storage_disjoint(bl,lin,pitch,rows,slices,lb,th,td);
    for (uint32_t z = 0; z < slices; z++)
        for (uint32_t y = 0; y < rows;) {
            uint32_t nr = rows-y < 8 ? rows-y : 8;
            uint8_t *row = lin + ((size_t)z * rows + y) * pitch;
            uint64_t origin = nvn_bl_offset(0, y, z, lb, rows, th, td);
            // Visit all live rows of a GOB before advancing to the next GOB.
            for (uint32_t x = 0; x < full; x += 64) {
                uint8_t *p = bl + origin + (x / 64) * block;
                uint32_t r=0;
                if (paired) {
                    if (to_linear) {
                        for (; r+1<nr; r+=2) gob_decode_pair(row+(size_t)r*pitch+x,pitch,p+(r/2)*64);
                    } else {
                        for (; r+1<nr; r+=2) gob_encode_pair(p+(r/2)*64,row+(size_t)r*pitch+x,pitch);
                    }
                }
                for (; r<nr; r++) {
                    uint8_t *q = p + (r/2)*64 + (r%2)*16;
                    uint8_t *l = row + (size_t)r*pitch + x;
                    if (to_linear) {
                        memcpy(l,q,16); memcpy(l+16,q+32,16);
                        memcpy(l+32,q+256,16); memcpy(l+48,q+288,16);
                    } else {
                        memcpy(q,l,16); memcpy(q+32,l+16,16);
                        memcpy(q+256,l+32,16); memcpy(q+288,l+48,16);
                    }
                }
            }
            for (uint32_t r=0; full<row_bytes && r<nr; r++) {
                uint8_t *p = bl + origin + (full/64)*block + (r/2)*64 + (r%2)*16;
                uint8_t *l = row + (size_t)r*pitch + full;
                gob_tail(p,l,row_bytes-full,to_linear);
            }
            y += nr;
        }
}

static int move(const nvn_texdesc *d, unsigned level, unsigned layer, uint8_t *bl, uint8_t *lin, size_t pitch, int to_linear) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    if (pitch < row_bytes) return -1;
    bl += base; uint32_t lb = nvn_tex_level_gobs(d, level) * 64;   // the row as laid out (padded in a sparse texture's tiled levels)
    if (lb < row_bytes) lb = row_bytes;
    move_rows(bl,lin,pitch,row_bytes,rows,slices,lb,th,td,to_linear);
    return 0;
}

int nvn_deswizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, void *dst, size_t dst_pitch) {
    return move(d, level, layer, (uint8_t *)src, (uint8_t *)dst, dst_pitch, 1);
}
int nvn_swizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, size_t src_pitch, void *dst) {
    return move(d, level, layer, (uint8_t *)dst, (uint8_t *)src, src_pitch, 0);
}
