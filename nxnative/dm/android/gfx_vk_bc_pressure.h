#ifndef NX2A_VK_BC_PRESSURE_H
#define NX2A_VK_BC_PRESSURE_H
#include <stdint.h>
#define NX_BC_PRESSURE_KB (1024ull * 1024)
#define NX_BC_SCRATCH_KEEP (16ull << 20)
#define NX_BC_SAMPLE_MAX_NS 5000000000ull
// A zero stamp means no valid low-memory observation. Zero available KiB
// is a valid critical sample; publish the low decision and time together.
static inline uint64_t nx_bc_pressure_stamp(uint64_t kb, int valid, uint64_t now) {
    return valid && kb < NX_BC_PRESSURE_KB ? now : 0;
}
static inline int nx_bc_pressure_fresh(uint64_t stamp, uint64_t now) {
    return stamp && now >= stamp && now - stamp <= NX_BC_SAMPLE_MAX_NS;
}
static inline int nx_bc_pressure_low(uint64_t kb, uint64_t stamp, uint64_t now) {
    return nx_bc_pressure_fresh(nx_bc_pressure_stamp(kb,1,stamp),now);
}
static inline int nx_bc_scratch_trim(uint64_t capacity, uint64_t used,
    uint64_t retained, uint64_t regular, int pressure) {
    if (!used && capacity > regular) return 1;
    return pressure && (capacity > NX_BC_SCRATCH_KEEP ||
        retained > NX_BC_SCRATCH_KEEP - capacity);
}
// Do not evict recently used native-BC scratch under pressure: that
// would recreate the same allocations on every ring turn.
static inline int nx_vk_scratch_trim(uint64_t capacity,uint64_t used,
    uint64_t retained,uint64_t regular,int pressure,int cpu_bc) {
    if(cpu_bc)return nx_bc_scratch_trim(capacity,used,retained,regular,pressure);
    return !used && pressure && nx_bc_scratch_trim(capacity,used,retained,regular,1);
}
static inline int nx_bc_image_block_empty(unsigned slots, unsigned free_slots) {
    return slots && slots == free_slots;
}
#endif
