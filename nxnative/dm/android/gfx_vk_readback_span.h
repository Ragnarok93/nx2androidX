#ifndef DM_VK_READBACK_SPAN_H
#define DM_VK_READBACK_SPAN_H
#include <stdint.h>
// Conservative contiguous hull of the bytes touched by a native color copy.
// Row/slice gaps inside the hull are retained; trailing padding is excluded.
static inline uint64_t dm_readback_span(uint32_t w,uint32_t h,uint32_t d,uint32_t layers,
        uint32_t row,uint32_t height,unsigned bw,unsigned bh,unsigned bytes) {
    if (!w || !h || !d || !layers || !bw || !bh || !bytes || (d>1 && layers>1) ||
        (row && (row<w || row%bw)) || (height && (height<h || height%bh))) return 0;
    uint64_t cols=((uint64_t)w+bw-1)/bw, rows=((uint64_t)h+bh-1)/bh;
    uint64_t pitch_cols=((uint64_t)(row?row:w)+bw-1)/bw;
    uint64_t pitch_rows=((uint64_t)(height?height:h)+bh-1)/bh;
    if (pitch_cols>UINT64_MAX/bytes) return 0;
    uint64_t pitch=pitch_cols*bytes, last=cols*bytes;
    if (rows-1>(UINT64_MAX-last)/pitch) return 0;
    uint64_t span=(rows-1)*pitch+last, slices=(uint64_t)d*layers;
    if (slices==1) return span;
    if (pitch_rows>UINT64_MAX/pitch) return 0;
    uint64_t slice=pitch_rows*pitch;
    if (slices-1>(UINT64_MAX-span)/slice) return 0;
    return (slices-1)*slice+span;
}
#endif
