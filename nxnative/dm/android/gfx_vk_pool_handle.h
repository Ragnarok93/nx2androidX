#ifndef GFX_VK_POOL_HANDLE_H
#define GFX_VK_POOL_HANDLE_H
#include <stdint.h>

// Guest handles have a 20-bit texture and a 12-bit sampler field. Host
// sampler IDs may be wider; host texture IDs must still fit 20 bits in
// this backend's packed representation. Reject overflow instead of
// silently aliasing another texture or sampler.
static inline uint64_t vk_pool_local_handle(uint64_t raw, int tb, int sb) {
    if (tb < 0 || sb < 0) return 0;
    uint64_t tid = raw & 0xfffffu, sid = (raw >> 20) & 0xfffu;
    if (tid) tid += (unsigned)tb;
    if (sid) sid += (unsigned)sb;
    if (tid > 0xfffffu || sid > INT32_MAX) return 0;
    return tid | (sid << 20);
}
static inline void vk_pool_resolve_deferred(uint64_t *handles, unsigned n, int tb, int sb) {
    for (unsigned i=0; i<n; ++i) handles[i] = vk_pool_local_handle(handles[i],tb,sb);
}
// A pool selection can change memory-sourced descriptor handles without
// any bind record or texture registration changing. Invalidate stage
// memos only on a real base change.
static inline void vk_pool_select(int *current, int next, uint64_t gen[6]) {
    if (*current == next) return;
    *current = next;
    for (unsigned st=0; st<6; ++st) ++gen[st];
}
#endif
