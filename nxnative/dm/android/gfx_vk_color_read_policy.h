#ifndef GFX_VK_COLOR_READ_POLICY_H
#define GFX_VK_COLOR_READ_POLICY_H
#include <stdint.h>
/* Captured BOTW composition samples slot 0 and slot 7 while both
 * remain attached. Only omit stores for slots proven unwritten. */
static inline unsigned vk_color_read_slots(uint64_t fs,unsigned outputs,uint32_t mask) {
    if (fs!=UINT64_C(0x2b8863c5e8ac8c3a)) return 0;
    unsigned slots=0;
    for (unsigned i=0;i<8;i+=7)
        if (!(outputs&(1u<<i)) || !(mask&(15u<<(4*i)))) slots|=1u<<i;
    return slots;
}
#endif
