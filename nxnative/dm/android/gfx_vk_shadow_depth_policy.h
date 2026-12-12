// A narrow, depth-preserving candidate for BOTW's sampled shadow resolve.
// Do not bypass comparison, change depth values, or enable the legacy
// Adreno workaround globally on RADV.
#ifndef GFX_VK_SHADOW_DEPTH_POLICY_H
#define GFX_VK_SHADOW_DEPTH_POLICY_H
#include <stdint.h>
static inline int vk_shadow_resolve_key(uint64_t fs) {
    return fs==UINT64_C(0xd5e832b905b4de22) ||
           fs==UINT64_C(0x324abc22514a77f8) ||
           fs==UINT64_C(0x61bc2dfc1dbf2b6c);
}
static inline int vk_shadow_late_depth(int enabled,int radv,uint64_t fs,
        int d16,unsigned layers,unsigned samples,int depth_test,int depth_write,
        int bias,int stencil,int replaces,uint64_t frame,uint64_t producer) {
    return enabled && radv && vk_shadow_resolve_key(fs) && d16 &&
           layers==1 && samples==1 && depth_test && !depth_write &&
           !bias && !stencil && !replaces && producer && producer<=frame &&
           frame-producer<=2;
}
#endif
