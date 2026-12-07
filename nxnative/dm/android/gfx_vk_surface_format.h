#pragma once
#include <stdint.h>
// The SDR composition pipeline does not implement HDR output transforms.
// Select an advertised format/color-space pair, not a format in isolation.
// Preserve the original exact-match and RGBA8 UNORM fallback preference.
static inline int dm_present_sdr_format(const VkSurfaceFormatKHR *formats,uint32_t count,VkFormat want,VkFormat *out) {
    if (!formats || !count || !out || want==VK_FORMAT_UNDEFINED) return 0;
    VkFormat fallback=VK_FORMAT_UNDEFINED;
    for (uint32_t i=0;i<count;i++) {
        if (formats[i].colorSpace!=VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
        VkFormat fmt=formats[i].format;
        if (fmt==VK_FORMAT_UNDEFINED) {
            if (count==1) {*out=want;return 1;}
            continue;
        }
        if (fmt==want) {*out=fmt;return 1;}
        if (fallback==VK_FORMAT_UNDEFINED || fmt==VK_FORMAT_R8G8B8A8_UNORM) fallback=fmt;
    }
    if (fallback==VK_FORMAT_UNDEFINED) return 0;
    *out=fallback;
    return 1;
}
