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
// A supported format/usage combination can still reject the requested
// extent, mip count, layers or sample count. Validate both backing choices.
static inline int vk_bc4_properties_fit(const VkImageCreateInfo *ci,const VkImageFormatProperties *p) {
    return ci->extent.width&&ci->extent.height&&ci->extent.depth&&
        ci->mipLevels&&ci->arrayLayers&&ci->samples&&!(ci->samples&(ci->samples-1))&&
        ci->extent.width<=p->maxExtent.width&&ci->extent.height<=p->maxExtent.height&&
        ci->extent.depth<=p->maxExtent.depth&&ci->mipLevels<=p->maxMipLevels&&
        ci->arrayLayers<=p->maxArrayLayers&&(p->sampleCounts&ci->samples);
}
// 0: original combination supported; 1: verified plain sampled backing;
// -1: neither valid. Never mutate the request on a failed fallback.
static inline int vk_bc4_plain_image(VkImageCreateInfo *ci, VkPhysicalDevice pd,
                                    PFN_vkGetPhysicalDeviceImageFormatProperties query) {
    if (!(ci->flags & VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT)) return 0;
    VkImageFormatProperties props;
    VkResult r = query(pd, ci->format, ci->imageType, ci->tiling, ci->usage, ci->flags, &props);
    if (r == VK_SUCCESS && vk_bc4_properties_fit(ci,&props)) return 0;
    if (r != VK_SUCCESS && r != VK_ERROR_FORMAT_NOT_SUPPORTED) return -1;
    VkImageCreateFlags flags = ci->flags & ~(VkImageCreateFlags)(VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT);
    VkImageUsageFlags usage = ci->usage & ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    r = query(pd, ci->format, ci->imageType, ci->tiling, usage, flags, &props);
    if (r != VK_SUCCESS || !vk_bc4_properties_fit(ci,&props)) return -1;
    ci->flags = flags;
    ci->usage = usage;
    return 1;
}
