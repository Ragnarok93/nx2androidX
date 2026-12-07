#pragma once
#include <stdint.h>
#include <stddef.h>
// NVN implicit linear rows follow the storage alignment, not tight pitch.
// Check the final accessed byte before staging or binding guest memory.
static inline int vk_linear_span(uint64_t pitch,uint32_t explicit_stride,uint32_t alignment,
        uint64_t rows,uint64_t size,size_t *stride_out,size_t *span_out) {
    if (!pitch || !rows || pitch>SIZE_MAX || !stride_out || !span_out) return 0;
    uint64_t stride=explicit_stride;
    if (!stride) {
        if (!alignment || (alignment&(alignment-1)) || pitch>UINT64_MAX-(alignment-1)) return 0;
        stride=(pitch+alignment-1)&~((uint64_t)alignment-1);
    }
    if (stride<pitch || stride>SIZE_MAX || pitch>size || rows-1>(size-pitch)/stride) return 0;
    uint64_t span=(rows-1)*stride+pitch;
    if (span>SIZE_MAX || rows>SIZE_MAX/pitch) return 0;
    *stride_out=(size_t)stride;*span_out=(size_t)span;
    return 1;
}
