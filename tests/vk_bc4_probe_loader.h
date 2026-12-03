/* Standalone probe dispatch: all calls use one selected Vulkan loader.
 * No platform Vulkan linkage or fallback after a custom-driver request. */
#pragma once
#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define PROBE_INSTANCE_FNS(X) \
    X(vkCreateDevice) \
    X(vkDestroyInstance) \
    X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceFeatures) \
    X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceImageFormatProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceProperties2) \
    X(vkGetDeviceProcAddr)

#define PROBE_DEVICE_FNS(X) \
    X(vkAllocateCommandBuffers) \
    X(vkAllocateDescriptorSets) \
    X(vkAllocateMemory) \
    X(vkBeginCommandBuffer) \
    X(vkBindBufferMemory) \
    X(vkBindImageMemory) \
    X(vkCmdBeginRenderPass) \
    X(vkCmdBindDescriptorSets) \
    X(vkCmdBindPipeline) \
    X(vkCmdClearAttachments) \
    X(vkCmdCopyBufferToImage) \
    X(vkCmdCopyImageToBuffer) \
    X(vkCmdDispatch) \
    X(vkCmdEndRenderPass) \
    X(vkCmdPipelineBarrier) \
    X(vkCmdPushConstants) \
    X(vkCreateBuffer) \
    X(vkCreateCommandPool) \
    X(vkCreateComputePipelines) \
    X(vkCreateDescriptorPool) \
    X(vkCreateDescriptorSetLayout) \
    X(vkCreateFramebuffer) \
    X(vkCreateImage) \
    X(vkCreateImageView) \
    X(vkCreatePipelineLayout) \
    X(vkCreateRenderPass) \
    X(vkCreateSampler) \
    X(vkCreateShaderModule) \
    X(vkDestroyBuffer) \
    X(vkDestroyCommandPool) \
    X(vkDestroyDescriptorPool) \
    X(vkDestroyDescriptorSetLayout) \
    X(vkDestroyDevice) \
    X(vkDestroyFramebuffer) \
    X(vkDestroyImage) \
    X(vkDestroyImageView) \
    X(vkDestroyPipeline) \
    X(vkDestroyPipelineLayout) \
    X(vkDestroyRenderPass) \
    X(vkDestroySampler) \
    X(vkDestroyShaderModule) \
    X(vkEndCommandBuffer) \
    X(vkFreeMemory) \
    X(vkGetBufferMemoryRequirements) \
    X(vkGetDeviceQueue) \
    X(vkGetImageMemoryRequirements) \
    X(vkMapMemory) \
    X(vkQueueSubmit) \
    X(vkQueueWaitIdle) \
    X(vkResetCommandBuffer) \
    X(vkUnmapMemory) \
    X(vkUpdateDescriptorSets)

static PFN_vkGetInstanceProcAddr probe_gipa;
static PFN_vkCreateInstance vkCreateInstance;
#define PROBE_DECL(n) static PFN_##n n;
PROBE_INSTANCE_FNS(PROBE_DECL)
PROBE_DEVICE_FNS(PROBE_DECL)
#undef PROBE_DECL

static unsigned probe_expected_id;
static void probe_die(const char *what) {
    fprintf(stderr,"BC4 loader: %s\n",what);
    exit(2);
}
static void probe_open(int argc,char **argv) {
    void *lib=NULL;
    if(argc==2 && !strcmp(argv[1],"--system")) {
#ifdef __ANDROID__
        lib=dlopen("libvulkan.so",RTLD_NOW|RTLD_LOCAL);
#else
        lib=dlopen("libvulkan.so.1",RTLD_NOW|RTLD_LOCAL);
#endif
    } else if(argc==5 && !strcmp(argv[1],"--custom")) {
        /* The same adrenotools ABI and flags used by gfx_vk_core.c.
         * Paths are explicit so the diagnostic does not depend on app-private
         * settings or pretend to have access to an installed APK's files. */
        const char *hook=argv[2],*driver=argv[3],*slash=strrchr(driver,'/');
        char hooks[PATH_MAX],dir[PATH_MAX],loader[PATH_MAX];
        if(hook[0]!='/'||driver[0]!='/'||!slash||!slash[1])probe_die("absolute hook directory and driver library required");
        char *end=NULL;unsigned long id=strtoul(argv[4],&end,10);
        if(!argv[4][0]||argv[4][0]<'0'||argv[4][0]>'9'||*end||!id||id>UINT32_MAX)
            probe_die("explicit numeric expected Vulkan driver ID required");
        probe_expected_id=(unsigned)id;
        int a=snprintf(hooks,sizeof hooks,"%s%s",hook,hook[strlen(hook)-1]=='/'?"":"/");
        int b=snprintf(dir,sizeof dir,"%.*s/",(int)(slash-driver),driver);
        int d=snprintf(loader,sizeof loader,"%slibadrenotools.so",hooks);
        if(a<0||b<0||d<0||(size_t)a>=sizeof hooks||(size_t)b>=sizeof dir||(size_t)d>=sizeof loader)
            probe_die("loader path too long");
        void *at=dlopen(loader,RTLD_NOW|RTLD_LOCAL);
        if(!at)probe_die("could not open libadrenotools.so; no fallback");
        void *(*open_vk)(int,int,const char*,const char*,const char*,const char*,const char*,void**)=
            (void *(*)(int,int,const char*,const char*,const char*,const char*,const char*,void**))dlsym(at,"adrenotools_open_libvulkan");
        if(!open_vk)probe_die("missing adrenotools_open_libvulkan");
        lib=open_vk(RTLD_NOW|RTLD_LOCAL,1,NULL,hooks,dir,slash+1,NULL,NULL);
        if(!lib)probe_die("custom loader failed; no fallback");
    } else probe_die("usage: bc4-pixels --system | --custom /hook-dir /driver.so expected-driver-id");
    if(!lib)probe_die("could not open Vulkan loader");
    probe_gipa=(PFN_vkGetInstanceProcAddr)dlsym(lib,"vkGetInstanceProcAddr");
    if(!probe_gipa)probe_die("missing vkGetInstanceProcAddr");
    vkCreateInstance=(PFN_vkCreateInstance)probe_gipa(VK_NULL_HANDLE,"vkCreateInstance");
    if(!vkCreateInstance)probe_die("missing vkCreateInstance");
}
static void probe_load_instance(VkInstance instance) {
#define PROBE_LOAD(n) n=(PFN_##n)probe_gipa(instance,#n);if(!n)probe_die("missing " #n);
    PROBE_INSTANCE_FNS(PROBE_LOAD)
#undef PROBE_LOAD
}
static void probe_load_device(VkDevice dev) {
#define PROBE_LOAD(n) n=(PFN_##n)vkGetDeviceProcAddr(dev,#n);if(!n)probe_die("missing " #n);
    PROBE_DEVICE_FNS(PROBE_LOAD)
#undef PROBE_LOAD
}
static void probe_check_driver(VkPhysicalDevice pd) {
    VkPhysicalDeviceDriverProperties driver={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceIDProperties id={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES,.pNext=&driver};
    VkPhysicalDeviceProperties2 props={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,.pNext=&id};
    vkGetPhysicalDeviceProperties(pd,&props.properties);
    if(props.properties.apiVersion<VK_API_VERSION_1_2)
        probe_die("Vulkan 1.2 driver properties required");
    vkGetPhysicalDeviceProperties2(pd,&props);
    printf("BC4 driver: ID=%u name=%s info=%s version=0x%x Vulkan=%u.%u.%u UUID=",
        (unsigned)driver.driverID,driver.driverName,driver.driverInfo,props.properties.driverVersion,
        VK_API_VERSION_MAJOR(props.properties.apiVersion),VK_API_VERSION_MINOR(props.properties.apiVersion),VK_API_VERSION_PATCH(props.properties.apiVersion));
    for(unsigned i=0;i<VK_UUID_SIZE;i++)printf("%02x",id.driverUUID[i]);
    putchar('\n');fflush(stdout);
    if(probe_expected_id && (unsigned)driver.driverID!=probe_expected_id)
        probe_die("selected driver ID mismatch; no fallback");
}
