#pragma once
// Include after Vulkan declarations. Views expose only the usage needed by
// their role, and never advertise usage absent on the underlying image.
enum { VK_VIEW_SAMPLE=0, VK_VIEW_ATTACHMENT=1, VK_VIEW_STORAGE=2 };
static inline VkImageUsageFlags vk_view_usage(int role,VkImageUsageFlags image,
                                              VkFormatFeatureFlags features) {
    VkImageUsageFlags wanted=0;
    if (role==VK_VIEW_SAMPLE) {
        if (features&VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) wanted=VK_IMAGE_USAGE_SAMPLED_BIT;
    } else if (role==VK_VIEW_STORAGE) {
        if (features&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) wanted=VK_IMAGE_USAGE_STORAGE_BIT;
    } else if (role==VK_VIEW_ATTACHMENT) {
        if (features&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) wanted|=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (features&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) wanted|=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    return wanted&image;
}
