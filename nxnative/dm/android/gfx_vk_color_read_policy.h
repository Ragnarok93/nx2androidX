#ifndef GFX_VK_COLOR_READ_POLICY_H
#define GFX_VK_COLOR_READ_POLICY_H
#include <stdint.h>
/* Sampled attachments seen in BOTW composition and deferred lighting.
 * A binding match by itself never permits discarding a shader write. */
static inline unsigned vk_color_read_slots(uint64_t fs,unsigned outputs,uint32_t mask) {
    unsigned sampled;
    switch (fs) {
    case UINT64_C(0x2b8863c5e8ac8c3a): sampled=0x81; break;
    // Filtered shadow input is still attached as MRT 5.
    case UINT64_C(0x3d63fd0962f02eb6):
    case UINT64_C(0x1c3e5968474e37e6):
    case UINT64_C(0xc7929b0aa32a66c1): sampled=1u<<5; break;
    // Both lighting layers are visible to the shader, layer 1 is bound.
    case UINT64_C(0x0a56f005e457b9cc): sampled=1u<<1; break;
    default: return 0;
    }
    unsigned slots=0;
    for (unsigned i=0;i<8;i++)
        if (!(outputs&(1u<<i)) || !(mask&(15u<<(4*i)))) slots|=1u<<i;
    return slots & sampled;
}
#endif
