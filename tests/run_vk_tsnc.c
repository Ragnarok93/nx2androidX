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
// Sweep every BC1 selector at every valid and padded location, including
// equal endpoints and both color orderings, across small odd-sized mips.
static void test_opacity(void) {
    uint8_t data[16*8]={0};
    nx_tsnc_surface src={.count=1};
    size_t total=0;
    for(unsigned w=1;w<=16;w++) for(unsigned h=1;h<=16;h++){
        unsigned cols=(w+3)/4,rows=(h+3)/4;
        src.mip[0]=(nx_tsnc_mip){data,w,h,cols*rows*8};
        for(unsigned x=0;x<cols*4;x++) for(unsigned y=0;y<rows*4;y++){
            unsigned byte=((y/4)*cols+x/4)*8;
            for(unsigned c=0;c<3;c++){
                data[byte]=c==1;
                data[byte+2]=c==2;
                for(unsigned idx=0;idx<4;idx++){
                    data[byte+4+y%4]=idx<<(2*(x%4));
                    int opaque=(x>=w || y>=h || c==1 || idx!=3);
                    assert(nx_tsnc_opaque_bc1(&src,1,w,h)==opaque);
                    total++;
                }
                memset(data+byte,0,8);
            }
        }
    }
    assert(total==307200);
}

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

    VkImageViewCreateInfo v={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .viewType=VK_IMAGE_VIEW_TYPE_2D,.format=VK_FORMAT_BC1_RGBA_SRGB_BLOCK,
        .subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,3,0,1}};
    uint32_t code;
    unsigned gamma;
    uint8_t data[32]={0};
    nx_tsnc_bundle b={0};
    b.latent[0].count=3;
    b.latent[0].mip[0]=(nx_tsnc_mip){data,5,3,16};
    b.latent[0].mip[1]=(nx_tsnc_mip){data+16,2,1,8};
    b.latent[0].mip[2]=(nx_tsnc_mip){data+24,1,1,8};
    nx_tsnc_surface src=b.latent[0];
    assert(!nx_tsnc_view(&v,&b,NULL,&code,&gamma));
    data[12]=0xfc; data[15]=0xff; // padding outside 5x3
    assert(nx_tsnc_view(&v,&b,&src,&code,&gamma) && gamma && code==(8+128+2048));
    data[14]=3; // last valid texel in the second block
    assert(!nx_tsnc_view(&v,&b,&src,&code,&gamma));
    data[8]=1; // four-color mode, index 3 is opaque
    assert(nx_tsnc_view(&v,&b,&src,&code,&gamma));
    data[28]=3;
    assert(!nx_tsnc_view(&v,&b,&src,&code,&gamma));
    data[28]=0;
    src.mip[2].size=7;
    assert(!nx_tsnc_view(&v,&b,&src,&code,&gamma));
    v.components.a=VK_COMPONENT_SWIZZLE_ONE;
    assert(nx_tsnc_view(&v,&b,NULL,&code,&gamma));
    v.components.r=VK_COMPONENT_SWIZZLE_A;
    assert(!nx_tsnc_view(&v,&b,NULL,&code,&gamma));
    v.components=(VkComponentMapping){0};
    v.format=VK_FORMAT_BC4_UNORM_BLOCK;
    assert(nx_tsnc_view(&v,&b,NULL,&code,&gamma) && !gamma && code==(24+192+2048));
    v.components=(VkComponentMapping){VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_R,
                                      VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_R};
    assert(nx_tsnc_view(&v,&b,NULL,&code,&gamma) && code==0);
    v.format=VK_FORMAT_BC4_SNORM_BLOCK;
    assert(!nx_tsnc_view(&v,&b,NULL,&code,&gamma));
    v.format=VK_FORMAT_BC5_UNORM_BLOCK;
    v.subresourceRange.levelCount=1;
    assert(!nx_tsnc_view(&v,&b,NULL,&code,&gamma));
}
#endif

int main(void) {
#ifndef BC_COLD_TEST
    test_opacity();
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
