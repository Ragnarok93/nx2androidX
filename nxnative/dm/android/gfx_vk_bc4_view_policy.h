#pragma once
// Match radv_xclipse_bc4_bc3 in JimVulkan v1.9.0 (cc87fdf712):
// a nonempty environment value wins over the Android property.
static inline int vk_bc4_carrier_requested(const char *env, const char *property) {
    const char *value = env && *env ? env : property;
    return value && *value && *value != '0';
}
static inline int vk_bc4_standin_mode(int mode, int plain_backing) {
    return mode == 1 && plain_backing ? 2 : mode;
}
// 0: original combination supported; 1: verified plain sampled backing;
// -1: neither valid. Never mutate the request on a failed fallback.
static inline int vk_bc4_plain_image(VkImageCreateInfo *ci, VkPhysicalDevice pd,
                                    PFN_vkGetPhysicalDeviceImageFormatProperties query) {
    if (!(ci->flags & VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT)) return 0;
    VkImageFormatProperties props;
    VkResult r = query(pd, ci->format, ci->imageType, ci->tiling, ci->usage, ci->flags, &props);
    if (r == VK_SUCCESS) return 0;
    if (r != VK_ERROR_FORMAT_NOT_SUPPORTED) return -1;
    VkImageCreateFlags flags = ci->flags & ~(VkImageCreateFlags)(VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT);
    VkImageUsageFlags usage = ci->usage & ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    r = query(pd, ci->format, ci->imageType, ci->tiling, usage, flags, &props);
    if (r != VK_SUCCESS || ci->extent.width > props.maxExtent.width ||
        ci->extent.height > props.maxExtent.height || ci->extent.depth > props.maxExtent.depth ||
        ci->mipLevels > props.maxMipLevels || ci->arrayLayers > props.maxArrayLayers ||
        !(props.sampleCounts & ci->samples)) return -1;
    ci->flags = flags;
    ci->usage = usage;
    return 1;
}
