// Standalone harness for the production startup probe. Compile next to a
// generated tsnc_decode_comp.spv.h using tests/run_vk_tsnc.py.
#include <vulkan/vulkan_core.h>
#include <stdio.h>
#include <stdlib.h>
#define VKLOG(...) do { printf(__VA_ARGS__); putchar('\n'); } while(0)
static struct {
    VkDevice dev;
    VkPhysicalDevice pd;
    VkQueue q;
    unsigned qf, has_bc, bc_cpu_mask;
    VkPhysicalDeviceMemoryProperties mem;
} V;
#ifdef BC_COLD_TEST
#include "run_vk_bc_cold.h"
#else
#include "probe.inc"
#include <assert.h>
static void test_sampler(void) {
    VkSamplerCreateInfo s={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter=VK_FILTER_LINEAR,.maxLod=5,.mipLodBias=-1,
        .addressModeU=VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
        .addressModeV=VK_SAMPLER_ADDRESS_MODE_REPEAT};
    VkSamplerCreateInfo maps[]={s,s,s};
    nx_tsnc_request r={0};
    assert(nx_tsnc_sampler(maps,5,&r));
    assert(r.q.flags==512+5*64+16+8 && r.max_lod==5 && r.bias==-1);
#define REJECT(field,value) do { maps[2].field=value; assert(!nx_tsnc_sampler(maps,5,&r)); maps[2]=s; } while(0)
    REJECT(anisotropyEnable,1);
    REJECT(compareEnable,1);
    REJECT(unnormalizedCoordinates,1);
    REJECT(pNext,&s);
    REJECT(mipLodBias,0);
    REJECT(minFilter,VK_FILTER_LINEAR);
    REJECT(mipmapMode,VK_SAMPLER_MIPMAP_MODE_LINEAR);
    REJECT(addressModeU,VK_SAMPLER_ADDRESS_MODE_REPEAT);
    REJECT(maxLod,NAN);
#undef REJECT
    for (int i=0;i<3;i++) maps[i].addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    assert(!nx_tsnc_sampler(maps,5,&r));
}
#endif

int main(void) {
#ifndef BC_COLD_TEST
    test_sampler();
#endif
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_1};
    VkInstanceCreateInfo ic={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VkInstance instance;
    if (vkCreateInstance(&ic,NULL,&instance)!=VK_SUCCESS) return 1;
    uint32_t n=1;
    int pass=0;
    VkResult status=vkEnumeratePhysicalDevices(instance,&n,&V.pd);
    if (status<0 || !n) goto done;
    vkGetPhysicalDeviceMemoryProperties(V.pd,&V.mem);
    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceFeatures(V.pd,&features);
    if (!features.textureCompressionBC) goto done;
    V.has_bc=1;
    vkGetPhysicalDeviceQueueFamilyProperties(V.pd,&n,NULL);
    VkQueueFamilyProperties *q=calloc(n,sizeof *q);
    if (!q) goto done;
    vkGetPhysicalDeviceQueueFamilyProperties(V.pd,&n,q);
    VkQueueFlags required=VK_QUEUE_COMPUTE_BIT|VK_QUEUE_GRAPHICS_BIT;
    while (V.qf<n && (q[V.qf].queueFlags&required)!=required) V.qf++;
    free(q);
    if (V.qf==n) goto done;
    float priority=1;
    VkDeviceQueueCreateInfo qc={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex=V.qf,.queueCount=1,.pQueuePriorities=&priority};
    VkDeviceCreateInfo dc={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,
        .pQueueCreateInfos=&qc,.pEnabledFeatures=&features};
    if (vkCreateDevice(V.pd,&dc,NULL,&V.dev)!=VK_SUCCESS) goto done;
    vkGetDeviceQueue(V.dev,V.qf,0,&V.q);
#ifdef BC_COLD_TEST
    pass=bc_cold_test();
#else
    pass=vk_tsnc_probe();
#endif
    vkDeviceWaitIdle(V.dev);
    vkDestroyDevice(V.dev,NULL);
done:
    vkDestroyInstance(instance,NULL);
    return pass ? 0 : 1;
}
