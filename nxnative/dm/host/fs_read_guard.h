#pragma once
#include <stdint.h>
// Host handles are nonzero table indices. Both packed and ordinary reads
// must fit in the signed file-offset domain before touching guest memory.
static inline int fs_read_args_valid(uint64_t h,int64_t off,uint64_t size,uint64_t limit) {
    return h && h < limit && off >= 0 && size <= (uint64_t)INT64_MAX - (uint64_t)off;
}
// Report the first 16 events, then powers of two. Separate counters for
// successful, short and failed save reads avoid hiding rare failures.
static inline int fs_save_read_report(uint64_t count) {
    return count && (count <= 16 || !(count & (count - 1)));
}
