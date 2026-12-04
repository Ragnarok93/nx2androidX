#pragma once
#include <string.h>

// Format properties are immutable for the selected physical device. Cache only
// this query, not image-format/usage admission or view creation results.
static inline VkFormatProperties format_properties_cached(
        PFN_vkGetPhysicalDeviceFormatProperties query, VkPhysicalDevice pd, VkFormat fmt) {
    static __thread VkPhysicalDevice device;
    static __thread PFN_vkGetPhysicalDeviceFormatProperties loader;
    static __thread struct { VkFormat format; VkFormatProperties props; int valid; } memo[64];
    if (device != pd || loader != query) {
        memset(memo, 0, sizeof memo);
        device = pd;
        loader = query;
    }
    unsigned slot = (unsigned)(((uint32_t)fmt * UINT32_C(0x9e3779b9)) >> 26);
    if (!memo[slot].valid || memo[slot].format != fmt) {
        query(pd, fmt, &memo[slot].props);
        memo[slot].format = fmt; memo[slot].valid = 1;
    }
    return memo[slot].props;
}
