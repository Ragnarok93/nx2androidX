#pragma once
#include <stdint.h>

// Reuse of a required submission slot may wait, but a speculative
// present or reclaim may only use resources already proven retired.
#define VK_REQUIRED_FENCE_WAIT_NS UINT64_C(2000000000)

static inline VkResult vk_wait_one_fence(PFN_vkWaitForFences wait, VkDevice dev,
                                         VkFence fence, int required) {
    return wait(dev, 1, &fence, VK_TRUE, required ? VK_REQUIRED_FENCE_WAIT_NS : 0);
}
