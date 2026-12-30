"""Run the Android present-timing loader path against partial Vulkan implementations."""
from pathlib import Path
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class TimingExtensions(unittest.TestCase):
    def test_optional_extension_negotiation(self):
        core = (DM / 'android/gfx_vk_core.c').read_text()

        def section(start, end):
            i = core.index(start)
            return core[i:core.index(end, i)]

        helpers = section('static int has_ext(', '// a feature struct as vk_init')
        instance = section('    const char *iext[', '    if (ir < 0) __android_log_print')
        device = section('    uint32_t timing_ext =', '#define VK_LOADD(')
        google = section('    if (V.has_dtiming && (!vkGetRefreshCycleDurationGOOGLE', '    // A driver can report')
        test = STUBS + helpers + '''
static int start_instance(void) {
''' + instance + '''
    assert(ir == VK_SUCCESS);
    return caps2;
}
static void start_device(int caps2, uint32_t ne) {
    const char *on[5] = {"VK_KHR_swapchain", "VK_GOOGLE_display_timing"};
    uint32_t non = 2;
    VkDeviceQueueCreateInfo qci = {0};
    VkPhysicalDeviceFeatures2 enf = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    V.has_dtiming = 1;
''' + device + google + '''
}
''' + CHECKS
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'check'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', DM / 'third_party/vulkan-headers/include',
                            '-x', 'c', '-', '-o', exe], input=test, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)


STUBS = r'''
#define _POSIX_C_SOURCE 200809L
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#define VKLOG(...) ((void)0)
#define vk_driver_startup_check(dr, label) assert((dr)==VK_SUCCESS)
static struct {
    VkInstance inst;
    VkPhysicalDeviceProperties props;
    VkPhysicalDevice pd;
    VkDevice dev;
    PFN_vkGetSwapchainTimingPropertiesEXT get_swapchain_timing;
    int has_dtiming;
} V;
static VkExtensionProperties ex[] = {
    {"VK_KHR_present_id2", 1}, {"VK_KHR_calibrated_timestamps", 1}, {"VK_EXT_present_timing", 3}
};
static int validate_missing, reject_caps, reject_device, missing_proc, enumerate_incomplete;
static int instances, devices, queries, proc_loads;
static VkBool32 id_feature = 1, timing_feature = 1;
static int vkGetRefreshCycleDurationGOOGLE = 1, vkGetPastPresentationTimingGOOGLE = 1;

static VkResult enumerate(const char *layer, uint32_t *n, VkExtensionProperties *list) {
    assert(!layer);
    *n = 1;
    if (list) {
        strcpy(list[0].extensionName, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        if (enumerate_incomplete) return VK_INCOMPLETE;
    }
    return VK_SUCCESS;
}
static VkResult vkCreateInstance(const VkInstanceCreateInfo *ci, void *alloc, VkInstance *out) {
    assert(!alloc && out == &V.inst && ci->enabledExtensionCount >= 2);
    assert(!strcmp(ci->ppEnabledExtensionNames[0],"VK_KHR_surface"));
    assert(!strcmp(ci->ppEnabledExtensionNames[1],"VK_KHR_android_surface"));
    instances++;
    if (ci->enabledLayerCount) {
        assert(!strcmp(ci->ppEnabledExtensionNames[2], "VK_EXT_debug_utils"));
        if (validate_missing) return VK_ERROR_LAYER_NOT_PRESENT;
    }
    if (ci->enabledExtensionCount > 2 + ci->enabledLayerCount) {
        assert(!strcmp(ci->ppEnabledExtensionNames[2 + ci->enabledLayerCount],
                       VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME));
        if (reject_caps) return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    return VK_SUCCESS;
}
static void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *features) {
    assert(pd == V.pd);
    VkPhysicalDevicePresentId2FeaturesKHR *id = features->pNext;
    VkPhysicalDevicePresentTimingFeaturesEXT *timing = id->pNext;
    assert(id->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR);
    assert(timing->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT);
    queries++;
    id->presentId2 = id_feature;
    timing->presentTiming = timing_feature;
}
static VkResult vkCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci,
                               void *alloc, VkDevice *out) {
    assert(pd == V.pd && !alloc && out == &V.dev);
    assert(((const VkPhysicalDeviceFeatures2*)ci->pNext)->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    const char *const *names = ci->ppEnabledExtensionNames;
    assert(!strcmp(names[0], "VK_KHR_swapchain") && !strcmp(names[1], "VK_GOOGLE_display_timing"));
    devices++;
    if (ci->enabledExtensionCount == 2) return VK_SUCCESS;
    assert(ci->enabledExtensionCount == 5);
    for (int i=0; i<3; i++) assert(!strcmp(names[2+i], ex[i].extensionName));
    return reject_device ? VK_ERROR_FEATURE_NOT_PRESENT : VK_SUCCESS;
}
static VkResult query(VkDevice d, VkSwapchainKHR s, VkSwapchainTimingPropertiesEXT *p, uint64_t *c) {
    (void)d; (void)s; (void)p; (void)c; return VK_NOT_READY;
}
static PFN_vkVoidFunction get_device_proc(VkDevice d, const char *name) {
    assert(d==V.dev && !strcmp(name,"vkGetSwapchainTimingPropertiesEXT"));
    proc_loads++;
    return missing_proc ? NULL : (PFN_vkVoidFunction)query;
}
static PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
static PFN_vkVoidFunction p_vkGetInstanceProcAddr(VkInstance inst, const char *name) {
    if (!strcmp(name, "vkGetDeviceProcAddr")) {
        assert(inst == V.inst);
        return (PFN_vkVoidFunction)get_device_proc;
    }
    assert(inst == NULL && !strcmp(name, "vkEnumerateInstanceExtensionProperties"));
    return (PFN_vkVoidFunction)enumerate;
}
'''

CHECKS = r'''
int main(void) {
    unsetenv("DM_VK_VALIDATE");
    enumerate_incomplete=1;
    assert(!start_instance() && instances == 1);
    enumerate_incomplete=0; reject_caps=1; instances=0;
    assert(!start_instance() && instances == 2);
    setenv("DM_VK_VALIDATE","1",1);
    validate_missing=1; reject_caps=0; instances=0;
    assert(start_instance() && instances == 2);
    validate_missing=0; instances=0;
    assert(start_instance() && instances == 1);

    V.props.apiVersion = VK_API_VERSION_1_3;
    const char *minimal[4] = {"VK_KHR_swapchain"};
    assert(!vk_timing_extensions(1,ex,3,minimal,1,3));
    assert(!vk_timing_extensions(1,ex,3,minimal,0,4));
    start_device(0,3);
    assert(!V.get_swapchain_timing && V.has_dtiming);
    for (int i=0; i<3; i++) {
        char saved = ex[i].extensionName[0];
        ex[i].extensionName[0] = 0;
        start_device(1,3);
        assert(!V.get_swapchain_timing);
        ex[i].extensionName[0] = saved;
    }
    ex[2].specVersion = 2;
    start_device(1,3);
    assert(!V.get_swapchain_timing && !queries);
    ex[2].specVersion = 3;
    id_feature=0;
    start_device(1,3);
    assert(!V.get_swapchain_timing);
    id_feature=1; timing_feature=0;
    start_device(1,3);
    assert(!V.get_swapchain_timing && !proc_loads && queries==2);
    timing_feature=1; reject_device=1; devices=0;
    start_device(1,3);
    assert(!V.get_swapchain_timing && !proc_loads && devices==2 && V.has_dtiming);
    reject_device=0; missing_proc=1;
    start_device(1,3);
    assert(!V.get_swapchain_timing && proc_loads==1 && V.has_dtiming);
    missing_proc=0;
    start_device(1,3);
    assert(V.get_swapchain_timing == query && V.has_dtiming);
    vkGetPastPresentationTimingGOOGLE=0;
    start_device(1,3);
    assert(V.get_swapchain_timing == query && !V.has_dtiming);
    start_device(0,3);
    assert(!V.get_swapchain_timing && !V.has_dtiming);
}
'''
