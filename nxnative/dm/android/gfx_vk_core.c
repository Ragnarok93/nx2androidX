// Android port, Vulkan backend: device, memory pools, submissions, completion (see gfx_vk.h).
//   Memory pools: NVN gives the GPU the game's own memory (GPU address = CPU address). Each pool's pages are replaced by an AHardwareBuffer mapped at the same
//   address (its dma-buf mmapped MAP_FIXED, contents copied over), and the same AHardwareBuffer is imported as a VkBuffer: the game's pointer is GPU memory,
//   CPU-cached and coherent on Adreno (measured: probes/vkzc.c). A pool the allocator refuses keeps its anonymous pages and gets a GPU copy refreshed before
//   every submission (vk_pools_sync), correct but slow, reported once.
//   Submissions: a ring of slots, each with a command pool (upload + main command buffers), descriptor pools, scratch memory and objects freed once the GPU has
//   passed it. A submission signals a timeline semaphore with its fence; a completion thread waits for it and then applies what the CPU may see of its work
//   (event writes, counter reports), as nvn_mtl.m does in its completion handler.
#define _GNU_SOURCE
#include "gfx_vk.h"
#include "gfx_vk_fence_wait.h"
#include "gfx_vk_adpf_threads.h"
#include <assert.h>
#include "driver_selection.h"
#include "radv_test_flags.h"
#include "gfx_vk_bc_pressure.h"
#include "gfx_vk_bc4_view_policy.h"
#include "gfx_vk_sgpu_freq.h"
#include "gfx_vk_ubd_changes.h"
#include "crash_trace.h"
#include "gfx_vk_img_alloc_plan.h"
#include "nvn_hmap.h"
#include "nvn_dirty.h"
#include "gfx_vk_pool_pressure.h"
#include "gfx_vk_pool_observation.h"
#include "gfx_vk_pool_restore.h"
#include "gfx_vk_retire_queue.h"
#include "gfx_vk_frame_timing.h"
#include "gfx_vk_replay_work.h"
#include "gfx_vk_replay_spans.h"
#include "gfx_vk_submit_timing.h"
#include "gfx_vk_diag_async.h"
#include "gfx_vk_fg_pressure.h"
#include "spatial_upscaler.h"
#include "gfx_vk_quality_recovery.h"
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
void crash_thread_init(void);   // the signal alternate stack is per thread (dm.h): the completion thread faults on a bad frame, and without it the crash is silent

#define VK_DEF(f) PFN_##f f;
VK_FNS(VK_DEF) VK_DEV_FNS(VK_DEF)
static PFN_vkGetInstanceProcAddr p_vkGetInstanceProcAddr;
// Set before the first frame. Reports the loader result, not merely which
// driver was imported into the builder. The string is immutable after publish.
static char g_vk_driver_status[128] = "Initializing";
static _Atomic int g_vk_driver_status_ready;
// The standalone host creates this private directory before Vulkan starts.
// Mesa's own driver cache is separate from our serialized pipeline cache.
// Honor existing driver-specific or XDG paths (BOTWRecompAndroid #783).
static void mesa_driver_cache(const char *dir) {
    if (!dir || *dir!='/' || getenv("MESA_SHADER_CACHE_DIR") ||
        getenv("MESA_GLSL_CACHE_DIR") || getenv("XDG_CACHE_HOME")) return;
    if (access(dir, W_OK | X_OK)==0) setenv("MESA_SHADER_CACHE_DIR", dir, 0);
}
const char *dm_vk_driver_status(void) {
    return atomic_load_explicit(&g_vk_driver_status_ready, memory_order_acquire)
        ? g_vk_driver_status : "Initializing";
}
vkdev_t V;
#include "gfx_vk_pipeline_cache.inc"
pthread_mutex_t g_vk_queue_mu = PTHREAD_MUTEX_INITIALIZER;   // VkQueue access is externally synchronized: submissions and presents
// Existing queue mutex protects producers and the nonblocking 600-present snapshot.
extern int vk_pass_dump_user_active(void);
static vk_diag_async g_vk_diag_async=VK_DIAG_ASYNC_INIT;
static void vk_diag_sink(const char *line) { VKLOG("%s",line); }
// Only source-tagged, noncritical timing summaries use this lossy path.
// Keep detailed capture records and failure/crash diagnostics synchronous.
static void vk_diag_summary(const char *fmt, ...) __attribute__((format(printf,1,2)));
static void vk_diag_summary(const char *fmt, ...) {
    if (!atomic_load_explicit(&g_vk_diag_async.ready,memory_order_acquire)) return;
    char line[VK_DIAG_ASYNC_LINE];
    va_list ap; va_start(ap,fmt);
    int n=vsnprintf(line,sizeof line,fmt,ap);
    va_end(ap);
    if (n>=0) vk_diag_async_put(&g_vk_diag_async,line);
}
void dm_vk_diag_async_start(void) {
    if (!vk_diag_async_start(&g_vk_diag_async,vk_diag_sink))
        VKLOG("[diagnostics] asynchronous summary writer unavailable");
}
void dm_vk_diag_async_drain(void) {
    if (!vk_diag_async_drain(&g_vk_diag_async))
        __android_log_print(ANDROID_LOG_WARN,"dmhost","diagnostic summary drain incomplete");
}
static vk_submit_timing g_replay_submit_timing[2]; // final, early split
void vk_replay_submit_report(uint64_t source) {
    vk_submit_timing window[2];
    // Diagnostics must not wait behind vkQueuePresentKHR. Retain counters
    // when the mutex is busy; the next successful report drains the window.
    if (pthread_mutex_trylock(&g_vk_queue_mu) != 0) return;
    for (unsigned i=0;i<2;i++) window[i]=vk_submit_timing_take(&g_replay_submit_timing[i]);
    pthread_mutex_unlock(&g_vk_queue_mu);
    if (!vk_pass_dump_user_active()) return;
    for (unsigned i=0;i<2;i++) {
        vk_submit_timing *p=&window[i];
        if (!p->calls) continue;
        vk_diag_summary("[perf] REPLAY_SUBMIT_WINDOW source=%llu kind=%s calls=%llu cbs=%llu lock_ns=%llu driver_ns=%llu max_lock_ns=%llu max_driver_ns=%llu",
            (unsigned long long)source,i?"early":"final",(unsigned long long)p->calls,(unsigned long long)p->cbs,
            (unsigned long long)p->lock_ns,(unsigned long long)p->driver_ns,
            (unsigned long long)p->max_lock_ns,(unsigned long long)p->max_driver_ns);
    }
}

// DM_VK_MEM_DIAG=1 at startup: observe copied-pool costs without changing memory protection or rendering.
static int mem_diag_on(void) {
    static _Thread_local int on = -1;
    if (on < 0) { const char *e = getenv("DM_VK_MEM_DIAG"); on = e && atoi(e); }
    return on;
}
static uint64_t mem_diag_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static void mem_diag_zc(unsigned stage, const char *name, uint64_t size, const char *kind, int error) {
    if (!mem_diag_on()) return;
    static _Atomic unsigned seen;
    if (atomic_fetch_or(&seen, 1u << stage) & (1u << stage)) return;
    VKLOG("[memdiag] zero-copy failed at %s: %s=%d, size=%llu, page_size=%d", name, kind, error, (unsigned long long)size, getpagesize());
}
static void mem_diag_note(unsigned phase, uint64_t start, uint64_t bytes) {
    static const char *const names[] = {"completion-wait", "cpu-to-gpu", "gpu-to-cpu", "pool-flush", "pool-invalidate", "merge-scan", "sync-scan", "sync-protect", "sync-upload", "sync-baseline"};
    static _Thread_local struct { uint64_t calls, ns, bytes, last; } stats[10];
    uint64_t end = mem_diag_ns(), elapsed = end - start;
    stats[phase].calls++; stats[phase].ns += elapsed; stats[phase].bytes += bytes;
    if (stats[phase].calls > 3 && end - stats[phase].last < 1000000000ull) return;
    uint64_t faults, preps; nvn_dirty_stats(&faults, &preps);
    // These page counts are process-wide, may overlap other threads, and are not SIGSEGV event counts.
    VKLOG("[memdiag] %s: last %.2f ms / %.2f MiB, mean %.2f ms / %.2f MiB (%llu calls); process fault-released-pages=%llu prep-pages=%llu",
          names[phase], elapsed / 1e6, bytes / 1048576.0, stats[phase].ns / 1e6 / stats[phase].calls,
          stats[phase].bytes / 1048576.0 / stats[phase].calls, (unsigned long long)stats[phase].calls,
          (unsigned long long)faults, (unsigned long long)preps);
    stats[phase].last = end;
}

static void mem_diag_copyback(uint64_t total, uint64_t invalidate, uint64_t calls, uint64_t bytes) {
    static _Thread_local uint64_t n, last, total_ns, invalidate_ns, total_bytes;
    n++; total_ns += total; invalidate_ns += invalidate; total_bytes += bytes;
    uint64_t now = mem_diag_ns(); if (n > 3 && now - last < 1000000000ull) return;
    last = now;
    // Invalidation includes its existing wrapper diagnostics; bytes are logical ranges, not allocation padding.
    VKLOG("[memdiag] copyback-breakdown: last total %.2f ms, invalidate %.2f ms (%.1f%%, %llu calls / %.2f MiB), other %.2f ms; mean total %.2f ms, invalidate %.2f ms (%.1f%%, %.2f MiB), %llu submissions",
        total / 1e6, invalidate / 1e6, total ? 100.0 * invalidate / total : 0.0,
        (unsigned long long)calls, bytes / 1048576.0, (total - invalidate) / 1e6,
        total_ns / 1e6 / n, invalidate_ns / 1e6 / n, total_ns ? 100.0 * invalidate_ns / total_ns : 0.0,
        total_bytes / 1048576.0 / n, (unsigned long long)n);
}

static void mem_diag_baselines(const uint64_t count[4], const uint64_t bytes[4]) {
    static _Thread_local uint64_t calls, last, total_count[4], total_bytes[4];
    for (int i = 0; i < 4; i++) { total_count[i] += count[i]; total_bytes[i] += bytes[i]; }
    uint64_t now = mem_diag_ns(); if (++calls > 3 && now - last < 1000000000ull) return;
    last = now;
    static const char *const names[] = {"resync", "untracked", "incomplete-uncached", "incomplete-other"};
    for (int i = 0; i < 4; i++) VKLOG("[memdiag] baseline-reason %s: last %llu copies / %.2f MiB; total %llu copies / %.2f MiB (%llu syncs)",
        names[i], (unsigned long long)count[i], bytes[i] / 1048576.0, (unsigned long long)total_count[i], total_bytes[i] / 1048576.0, (unsigned long long)calls);
}

uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++)
        if ((bits >> i & 1) && (V.mem.memoryTypes[i].propertyFlags & want) == want && !(V.mem.memoryTypes[i].propertyFlags & avoid)) return i;
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++) if ((bits >> i & 1) && (V.mem.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static void mem_diag_pool(uint64_t size, uint32_t bits, uint32_t selected) {
    if (!mem_diag_on()) return;
    VkMemoryPropertyFlags flags = V.mem.memoryTypes[selected].propertyFlags;
    uint32_t cached = vk_mem_type(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    VKLOG("[memdiag] copied buffer %.2f MiB: allowed-types %#x, selected type %u flags %#x (host-cached %s); cached candidate %d (candidate lookup only)",
        size / 1048576.0, bits, selected, flags, flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "yes" : "no", cached == UINT32_MAX ? -1 : (int)cached);
}

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1; return 0; }
static int is_on(const char *const *on, uint32_t n, const char *name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(on[i], name)) return 1; return 0; }

// VK_EXT_present_timing needs one optional instance extension before we
// know which device the Android loader will select. Query that same loader.
static int vk_surface_caps2_available(void) {
    PFN_vkEnumerateInstanceExtensionProperties enumerate = (PFN_vkEnumerateInstanceExtensionProperties)
        p_vkGetInstanceProcAddr(NULL, "vkEnumerateInstanceExtensionProperties");
    uint32_t n = 0;
    if (!enumerate || enumerate(NULL, &n, NULL) != VK_SUCCESS || !n) return 0;
    VkExtensionProperties *ext = calloc(n, sizeof *ext);
    int found = ext && enumerate(NULL, &n, ext) == VK_SUCCESS &&
        has_ext(ext, n, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    free(ext);
    return found;
}

// Only query the presentation engine's refresh interval. No per-present
// timestamps, present IDs or timing queues from EXT are requested, so do
// not change the enabled feature chain, swapchain flags or GOOGLE metadata.
static uint32_t vk_timing_extensions(int caps2, const VkExtensionProperties *ex, uint32_t ne,
                                     const char **on, uint32_t non, uint32_t capacity) {
    if (!caps2 || V.props.apiVersion < VK_API_VERSION_1_1 || non > capacity || capacity - non < 3 ||
        !is_on(on, non, VK_KHR_SWAPCHAIN_EXTENSION_NAME) ||
        !has_ext(ex, ne, VK_KHR_PRESENT_ID_2_EXTENSION_NAME) ||
        !has_ext(ex, ne, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) return 0;
    uint32_t i = 0;
    while (i < ne && strcmp(ex[i].extensionName, VK_EXT_PRESENT_TIMING_EXTENSION_NAME)) i++;
    if (i == ne || ex[i].specVersion < 3) return 0; // ratified timing properties ABI
    // Both bits are mandatory when the corresponding extension is exposed.
    // Reject an incomplete implementation before asking it for a device.
    VkPhysicalDevicePresentTimingFeaturesEXT timing = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT};
    VkPhysicalDevicePresentId2FeaturesKHR id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR, .pNext = &timing};
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &id};
    vkGetPhysicalDeviceFeatures2(V.pd, &features);
    if (!timing.presentTiming || !id.presentId2) return 0;
    on[non] = VK_KHR_PRESENT_ID_2_EXTENSION_NAME;
    on[non+1] = VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    on[non+2] = VK_EXT_PRESENT_TIMING_EXTENSION_NAME;
    return 3;
}

// a feature struct as vk_init queries it (sType, pNext, then VkBool32s; the largest, descriptor indexing, has 20); featx: its VkBool32s, all off if it is not chained
typedef struct { VkBaseOutStructure h; VkBool32 b[24]; } featx_t;
static VkBool32 *featx(featx_t *x, uint32_t n, VkStructureType s) { static VkBool32 off[24]; for (uint32_t i = 0; i < n; i++) if (x[i].h.sType == s) return x[i].b; return off; }   // (off: only 0 is written to it)

static void completion_start(void);
static void memlog_start(void);
static void zcf_pressure_start(void);
static void bc_img_blocks_pressure(int pressure,int report_bc);
static _Atomic uint64_t g_bc_available_kb, g_bc_low_ns;
static _Atomic uint64_t g_bc_scratch_bytes;
static void slots_init(void);
static VKAPI_ATTR VkBool32 VKAPI_CALL vk_validation_msg(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT *d, void *u) {
    (void)type; (void)u;   // each distinct message ID logged its first 3 times
    enum { NID = 512 }; static int32_t ids[NID]; static uint8_t cnt[NID]; static int nid; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu); int k = 0; for (; k < nid; k++) if (ids[k] == d->messageIdNumber) break;
    if (k == nid && nid < NID) ids[nid++] = d->messageIdNumber;
    int show = k < NID && cnt[k] < 3; if (k < NID && cnt[k] < 255) cnt[k]++; pthread_mutex_unlock(&mu);
    if (show) VKLOG("[RED] validation %s: %s", sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning", d->pMessage);
    return VK_FALSE;
}

// A custom loader can open successfully yet the hook may still load Samsung's system
// driver. In particular, a RADV Xclipse library must enumerate Mesa RADV, not merely
// some Vulkan 1.3 GPU (both the stock Xclipse and RADV satisfy that requirement).
static int drv_has_gpu(PFN_vkGetInstanceProcAddr g, const char *requested_driver) {
    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)g(NULL, "vkCreateInstance"); VkInstance in; int ok = 0;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "dmhost", 1, "nxnative", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    if (!ci || ci(&ici, NULL, &in)) return 0;
    PFN_vkEnumeratePhysicalDevices ep = (PFN_vkEnumeratePhysicalDevices)g(in, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties gp = (PFN_vkGetPhysicalDeviceProperties)g(in, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceProperties2 gp2 = (PFN_vkGetPhysicalDeviceProperties2)g(in, "vkGetPhysicalDeviceProperties2");
    PFN_vkDestroyInstance di = (PFN_vkDestroyInstance)g(in, "vkDestroyInstance");
    // The RADV Android driver is distributed as vulkan.radeon.so. Require its Vulkan
    // driver ID so a failed adrenotools hook cannot silently masquerade as RADV.
    const int expect_radv = requested_driver && (strstr(requested_driver, "radeon") || strstr(requested_driver, "radv"));
    const int expect_turnip = requested_driver && (strstr(requested_driver, "freedreno") || strstr(requested_driver, "turnip"));
    VkPhysicalDevice pd[8]; uint32_t n = 8;
    if (ep && gp && ep(in, &n, pd) >= 0) for (uint32_t i = 0; i < n && !ok; i++) {
        VkPhysicalDeviceProperties p; gp(pd[i], &p);
        VkPhysicalDeviceDriverProperties driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver };
        if (gp2) gp2(pd[i], &p2);
        const int is_radv = gp2 && driver.driverID == VK_DRIVER_ID_MESA_RADV;
        const int is_turnip = gp2 && driver.driverID == VK_DRIVER_ID_MESA_TURNIP;
        ok = p.apiVersion >= VK_API_VERSION_1_3 && (!expect_radv || is_radv) && (!expect_turnip || is_turnip);
        VKLOG("DM_VK_DRIVER: %s, Vulkan %u.%u, driver version 0x%x, driver ID %d (%s); RADV required %s",
              p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion),
              p.driverVersion, gp2 ? (int)driver.driverID : -1, gp2 ? driver.driverName : "unavailable",
              expect_radv ? "yes" : "no");
        if (expect_radv && !is_radv)
            VKLOG("[RED] DM_VK_DRIVER: requested RADV Xclipse but Vulkan enumerated a different driver; custom loader hook did not activate RADV");
        if (expect_turnip && !is_turnip)
            VKLOG("[RED] DM_VK_DRIVER: requested Turnip but Vulkan enumerated a different driver; custom loader hook did not activate Turnip");
    }
    if (di) di(in, NULL);
    return ok;
}

// Keep an explicit startup error separate from the durable selection.
static void vk_driver_startup_error(const char *reason) {
    const char *choice = getenv("DM_STANDALONE_DRIVER_CHOICE");
    const char *path = getenv("DM_STANDALONE_DRIVER_CONFIG");
    if (!choice || !path) return; // legacy developer and in-app player paths
    VKLOG("[RED] [driver] %s", reason);
    if (!dm_driver_write_startup_receipt(path, "driver-startup-error", choice, reason))
        VKLOG("[RED] [driver] Cannot save the startup failure receipt");
    _exit(EXIT_FAILURE); // the launcher offers recovery without re-entering this driver
}

static void vk_driver_startup_check(VkResult result, const char *operation) {
    if (result >= 0) return;
    char reason[160];
    snprintf(reason, sizeof reason, "%s failed during Vulkan initialization (%d).", operation, result);
    vk_driver_startup_error(reason);
    die("[vk] %s", reason);
}

static void vk_driver_track_startup(int starting) {
    const char *path = getenv("DM_STANDALONE_DRIVER_CONFIG");
    const char *choice = getenv("DM_STANDALONE_DRIVER_CHOICE");
    if (!path || !choice) return;
    if (starting) {
        struct timespec now;
        if (clock_gettime(CLOCK_REALTIME, &now)) return;
        char process[64];
        snprintf(process, sizeof process, "%ld\n%lld", (long)getpid(),
                 (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000);
        dm_driver_write_startup_receipt(path, "driver-startup-attempt", choice, process);
    } else {
        char attempt[1024];
        if (snprintf(attempt, sizeof attempt, "%s/driver-startup-attempt", path) < (int)sizeof attempt)
            unlink(attempt);
    }
}

void vk_init(void) {
    static int done; if (done) return; done = 1;
    vk_driver_track_startup(1);
    // DM_VK_DRIVER=<library>: a Vulkan driver the APK carries (Mesa's Turnip for Adreno; porter --vulkan-driver), loaded through libadrenotools (BSD-2-Clause), which the
    // APK carries beside it with its hook libraries: a second copy of the system's loader in a linker namespace of its own, whose driver is this library. The loader keeps
    // making the surface and the swapchain, which Turnip on Android has none of (the platform loader makes them over VK_ANDROID_native_buffer). TOTKDroid, a port of Tears
    // of the Kingdom 1.4.3 that also replays NVN on Vulkan, measured its Great Sky Island forest at GPU 16-17 ms a frame on Turnip on an Adreno 830 (docs/FPS-2026-10-31.md),
    // against 22-27 ms here on Qualcomm's driver.
    const char *drv = getenv("DM_VK_DRIVER"); void *lib = NULL; int custom_driver_loaded = 0;
    __android_log_print(ANDROID_LOG_INFO, "nx2a-vulkan", "Requested driver: %s", drv && *drv ? drv : "system");
    if (drv && *drv) {
        Dl_info di; char dir[512] = "", dirs[520] = "";   // the APK's extracted libraries (mkapk.py: extractNativeLibs), where adrenotools finds its hooks
        if (dladdr((void *)vk_init, &di) && di.dli_fname && strrchr(di.dli_fname, '/')) {
            snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(di.dli_fname, '/') - di.dli_fname), di.dli_fname); snprintf(dirs, sizeof dirs, "%s/", dir); }
        // The driver: a library of the APK's (the porter packed it), or a path of its own (the one the player imported in the game's
        // launcher, in the app's own folder). adrenotools loads it from that folder, in a linker namespace of its own.
        char drvdir[512] = "", drvname[256] = "";
        const char *slash = strrchr(drv, '/');
        if (slash) { snprintf(drvdir, sizeof drvdir, "%.*s/", (int)(slash - drv), drv); snprintf(drvname, sizeof drvname, "%s", slash + 1); }
        else { snprintf(drvdir, sizeof drvdir, "%s", dirs); snprintf(drvname, sizeof drvname, "%s", drv); }
        void *at = dlopen("libadrenotools.so", RTLD_NOW | RTLD_LOCAL);
        void *(*open_vk)(int, int, const char *, const char *, const char *, const char *, const char *, void **) =
            at ? (void *(*)(int, int, const char *, const char *, const char *, const char *, const char *, void **))dlsym(at, "adrenotools_open_libvulkan") : NULL;
        if (open_vk && *dir) mesa_driver_cache(getenv("DM_VK_PCACHE_DIR"));
        if (!open_vk || !*dir) VKLOG("[RED] DM_VK_DRIVER %s: no libadrenotools in the APK (%s); the system's driver instead", drv, at ? "no adrenotools_open_libvulkan" : dlerror());
        else if (!(lib = open_vk(RTLD_NOW | RTLD_LOCAL, 1 /* ADRENOTOOLS_DRIVER_CUSTOM */, NULL, dir, drvdir, drvname, NULL, NULL)))
            VKLOG("[RED] DM_VK_DRIVER %s: adrenotools could not load it from %s; the system's driver instead", drv, drvdir);
        else if (!(p_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr")) || !drv_has_gpu(p_vkGetInstanceProcAddr, drvname)) {
            VKLOG("[RED] DM_VK_DRIVER %s: no Vulkan 1.3 GPU through it; the system's driver instead", drv); lib = NULL; }   // (left loaded: a driver does not always unload cleanly)
        else { custom_driver_loaded = 1; VKLOG("Vulkan driver %s through adrenotools, not the system's (%s)", drvname, drvdir); }
    }
    if (!lib) {
        if (drv && *drv)
            vk_driver_startup_error("The selected driver could not load or could not expose a compatible Vulkan device.");
        if (!(lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL))) {
            vk_driver_startup_error("Android could not load the system Vulkan driver.");
            die("[vk] libvulkan.so: %s", dlerror());
        }
        p_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    }
    if (custom_driver_loaded) {
        const char *name = strrchr(drv, '/');
        name = name ? name + 1 : drv;
        snprintf(g_vk_driver_status, sizeof g_vk_driver_status, "Custom: %.100s", name);
    } else snprintf(g_vk_driver_status, sizeof g_vk_driver_status, "%s",
                    drv && *drv ? "System (fallback)" : "System");
    VKLOG("[driver] ACTIVE: %s; requested: %s", g_vk_driver_status, drv && *drv ? drv : "system");
    __android_log_print(ANDROID_LOG_INFO, "nx2a-vulkan", "Active loader: %s", g_vk_driver_status);
    atomic_store_explicit(&g_vk_driver_status_ready, 1, memory_order_release);
    if (!p_vkGetInstanceProcAddr) {
        vk_driver_startup_error("The driver did not expose the Vulkan loader entry point.");
        die("[vk] missing vkGetInstanceProcAddr");
    }
    vkCreateInstance = (PFN_vkCreateInstance)p_vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    if (!vkCreateInstance) {
        vk_driver_startup_error("The driver did not expose Vulkan instance creation.");
        die("[vk] missing vkCreateInstance");
    }
    const char *iext[4] = {"VK_KHR_surface", "VK_KHR_android_surface", "VK_EXT_debug_utils"};
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "dmhost", 1, "nxnative", 1, VK_API_VERSION_1_3};
    // DM_VK_VALIDATE=1: Khronos's validation layer, which the APK carries only when built with it (mkapk.py --extra-so); its messages go to the log
    int validate = getenv("DM_VK_VALIDATE") && atoi(getenv("DM_VK_VALIDATE"));
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    int caps2 = vk_surface_caps2_available();
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, layers, 0, iext};
    VkResult ir;
    for (;;) {
        ici.enabledLayerCount = validate ? 1u : 0u;
        ici.enabledExtensionCount = validate ? 3u : 2u;
        if (caps2) iext[ici.enabledExtensionCount++] = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
        ir = vkCreateInstance(&ici, NULL, &V.inst);
        if (ir == VK_SUCCESS) break;
        if (caps2 && ir != VK_ERROR_LAYER_NOT_PRESENT) {
            VKLOG("optional surface capabilities rejected (%d), retrying without EXT timing", ir);
            caps2 = 0;
        } else if (validate) {
            VKLOG("[RED] validation layer not available (%d): running without it", ir);
            validate = 0;
        } else break;
    }
    if (ir < 0) __android_log_print(ANDROID_LOG_ERROR, "nx2a-vulkan", "vkCreateInstance failed: %d", ir);
    vk_driver_startup_check(ir, "Vulkan instance creation");
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT mk = (PFN_vkCreateDebugUtilsMessengerEXT)p_vkGetInstanceProcAddr(V.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, NULL, 0,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, vk_validation_msg, NULL};
        VkDebugUtilsMessengerEXT m; if (mk && !mk(V.inst, &mi, NULL, &m)) VKLOG("validation layer on");
    }
#define VK_LOADI(f) f = (PFN_##f)p_vkGetInstanceProcAddr(V.inst, #f);
    VK_FNS(VK_LOADI)
    uint32_t n = 1;
    vk_driver_startup_check(vkEnumeratePhysicalDevices(V.inst, &n, &V.pd), "Vulkan device enumeration");
    if (!n) {
        vk_driver_startup_error("The selected driver did not report a Vulkan device.");
        die("[vk] no GPU");
    }
    vkGetPhysicalDeviceProperties(V.pd, &V.props); vkGetPhysicalDeviceMemoryProperties(V.pd, &V.mem);
    extern void dm_perf_gpu_vendor(uint32_t);
    dm_perf_gpu_vendor(V.props.vendorID);
    // the device names itself before any check below can stop: a Moto g 5G 2024's log (Adreno 619) ended at the timeline check with no GPU or driver named.
    // driver: as Qualcomm encodes it (VK_MAKE_VERSION: 512.530.0), with the raw value for other vendors
    { uint32_t d = V.props.driverVersion;
      VKLOG("GPU %s (vendor %#x, device %#x), Vulkan %u.%u.%u, driver %u.%u.%u (%#x)", V.props.deviceName, V.props.vendorID, V.props.deviceID, VK_API_VERSION_MAJOR(V.props.apiVersion),
            VK_API_VERSION_MINOR(V.props.apiVersion), VK_API_VERSION_PATCH(V.props.apiVersion), d >> 22, d >> 12 & 0x3ff, d & 0xfff, d); }
    uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &qn, NULL);
    VkQueueFamilyProperties qp[16]; if (qn > 16) qn = 16; vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &qn, qp);
    V.qf = 0; while (V.qf < qn && (qp[V.qf].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) V.qf++;
    if (V.qf == qn) {
        vk_driver_startup_error("The Vulkan device has no queue supporting graphics and compute.");
        die("[vk] no graphics + compute queue");
    }
    V.timestamp_bits = qp[V.qf].timestampValidBits;
    for (uint32_t i = 0; i < qn; i++)
        VKLOG("queue family %u: %u queues, flags %#x, %u timestamp bits%s",
              i, qp[i].queueCount, qp[i].queueFlags, qp[i].timestampValidBits,
              i == V.qf ? " (using one graphics + compute queue)" : "");
    uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(V.pd, NULL, &ne, NULL);
    VkExtensionProperties *ex = calloc(ne, sizeof *ex); vkEnumerateDeviceExtensionProperties(V.pd, NULL, &ne, ex);
    const char *want[] = {"VK_KHR_swapchain", "VK_ANDROID_external_memory_android_hardware_buffer", "VK_EXT_queue_family_foreign", "VK_EXT_custom_border_color",
                          "VK_EXT_robustness2", "VK_EXT_depth_clip_control", "VK_EXT_provoking_vertex", "VK_EXT_index_type_uint8", "VK_EXT_transform_feedback",
                          "VK_GOOGLE_display_timing", "VK_EXT_memory_budget"};
    V.driver_id = -1;
    // Identify the physical device used by the replay, including when a custom
    // loader falls back. The custom-loader discovery probe enumerates separately.
    if (vkGetPhysicalDeviceProperties2 && V.props.apiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceDriverProperties driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        int has_driver = V.props.apiVersion >= VK_API_VERSION_1_2 ||
                         has_ext(ex, ne, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME);
        VkPhysicalDeviceIDProperties id = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES,
                                          .pNext = has_driver ? &driver : NULL };
        VkPhysicalDeviceProperties2 props = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id };
        vkGetPhysicalDeviceProperties2(V.pd, &props);
        if (has_driver) V.driver_id = (int)driver.driverID;
        char uuid[VK_UUID_SIZE * 2 + 1];
        for (unsigned i = 0; i < VK_UUID_SIZE; ++i) snprintf(uuid + i * 2, 3, "%02x", id.driverUUID[i]);
        Dl_info loader = {0};
        dladdr((void *)p_vkGetInstanceProcAddr, &loader);
        VKLOG("[driver] selected Vulkan device: driver ID %d, name '%s', info '%s', version %#x, UUID %s, %s; loader '%s'",
              has_driver ? (int)driver.driverID : -1, has_driver ? driver.driverName : "unavailable",
              has_driver ? driver.driverInfo : "unavailable", V.props.driverVersion, uuid,
              g_vk_driver_status, loader.dli_fname ? loader.dli_fname : "unavailable");
    }
    const char *on[64]; uint32_t non = 0;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) if (has_ext(ex, ne, want[i])) on[non++] = want[i]; else VKLOG("device has no %s", want[i]);
    // NVN vertex streams step per N instances (gfx_vk_exec.c build_pipeline's divisor state): VK_EXT_vertex_attribute_divisor, or the KHR one (core in Vulkan 1.4, the same
    // structures and type values) on a device that offers only that (the Mali-G715). Not enabled before, while pipelines chained its state all the same (invalid usage)
    const char *div_ext = has_ext(ex, ne, "VK_EXT_vertex_attribute_divisor") ? "VK_EXT_vertex_attribute_divisor" : has_ext(ex, ne, "VK_KHR_vertex_attribute_divisor") ? "VK_KHR_vertex_attribute_divisor" : NULL;
    if (div_ext) on[non++] = div_ext;
    // A Vulkan 1.1 or 1.2 device (Legion Y700 2023, Adreno 730: its stock driver reports 1.1) has what the replay uses from 1.2 / 1.3 as extensions: they are enabled
    // when present, so the features chained below and the functions loaded by their KHR names are valid there. A 1.3 device needs none of them
    int v12 = V.props.apiVersion >= VK_API_VERSION_1_2, v13 = V.props.apiVersion >= VK_API_VERSION_1_3; uint32_t npromo = 0;
    static const char *promo12[] = {"VK_KHR_create_renderpass2", "VK_KHR_imageless_framebuffer", "VK_KHR_image_format_list", "VK_KHR_depth_stencil_resolve", "VK_KHR_timeline_semaphore",
        "VK_KHR_shader_float16_int8", "VK_KHR_8bit_storage", "VK_EXT_descriptor_indexing", "VK_EXT_scalar_block_layout", "VK_KHR_uniform_buffer_standard_layout",
        "VK_KHR_shader_float_controls", "VK_KHR_spirv_1_4", "VK_KHR_vulkan_memory_model", "VK_KHR_separate_depth_stencil_layouts", "VK_EXT_host_query_reset",
        "VK_KHR_sampler_mirror_clamp_to_edge", "VK_KHR_draw_indirect_count", "VK_KHR_buffer_device_address", "VK_EXT_shader_viewport_index_layer", "VK_EXT_sampler_filter_minmax",
        "VK_KHR_shader_subgroup_extended_types", "VK_KHR_shader_atomic_int64", "VK_KHR_driver_properties"};
    static const char *promo13[] = {"VK_EXT_image_robustness", "VK_KHR_dynamic_rendering", "VK_KHR_synchronization2", "VK_EXT_shader_demote_to_helper_invocation",
        "VK_EXT_subgroup_size_control", "VK_KHR_copy_commands2", "VK_KHR_maintenance4", "VK_KHR_format_feature_flags2", "VK_EXT_extended_dynamic_state",
        "VK_KHR_zero_initialize_workgroup_memory", "VK_KHR_shader_terminate_invocation", "VK_EXT_inline_uniform_block", "VK_EXT_pipeline_creation_cache_control",
        "VK_EXT_texel_buffer_alignment", "VK_EXT_4444_formats", "VK_KHR_shader_integer_dot_product", "VK_EXT_private_data"};
    for (unsigned i = 0; !v12 && i < sizeof promo12 / sizeof *promo12 && non < 64; i++) if (has_ext(ex, ne, promo12[i])) { on[non++] = promo12[i]; npromo++; }
    for (unsigned i = 0; !v13 && i < sizeof promo13 / sizeof *promo13 && non < 64; i++) if (has_ext(ex, ne, promo13[i])) { on[non++] = promo13[i]; npromo++; }
    // App requests Vulkan 1.3: maintenance5 is an extension even on a 1.4
    // physical device. Its dependency dynamic rendering is core on 1.3.
    if (v13 && non < 64 && has_ext(ex, ne, "VK_KHR_maintenance5"))
        on[non++] = "VK_KHR_maintenance5";
    if (v13) {
        V.texel_alignment.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_PROPERTIES;
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &V.texel_alignment};
        vkGetPhysicalDeviceProperties2(V.pd, &p2);
    }
    // features: what the replay uses when the device has it. VkPhysicalDeviceVulkan11/12/13Features are valid only on a 1.2 / 1.3 device (a 1.1 driver ignores
    // them and nothing would be enabled); below that, the same features come through Vulkan 1.1's own structs and those of the extensions enabled above (xf)
    static const struct { const char *ext; VkStructureType s; } XF[] = {   // ext NULL: Vulkan 1.1 core, VkPhysicalDeviceVulkan11Features's members
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES},
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES},
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES},
        {"VK_KHR_imageless_framebuffer", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES}, {"VK_KHR_timeline_semaphore", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES},
        {"VK_KHR_shader_float16_int8", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES}, {"VK_KHR_8bit_storage", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES},
        {"VK_EXT_descriptor_indexing", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES}, {"VK_EXT_scalar_block_layout", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES},
        {"VK_KHR_uniform_buffer_standard_layout", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES}, {"VK_KHR_vulkan_memory_model", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES},
        {"VK_KHR_separate_depth_stencil_layouts", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES}, {"VK_EXT_host_query_reset", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES},
        {"VK_KHR_buffer_device_address", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES}, {"VK_KHR_shader_subgroup_extended_types", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES},
        {"VK_KHR_shader_atomic_int64", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES},   // (mirror clamp, indirect count, minmax, viewport layer: the extension is the feature)
        {"VK_KHR_dynamic_rendering", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES}, {"VK_KHR_synchronization2", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES},
        {"VK_EXT_shader_demote_to_helper_invocation", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES}, {"VK_EXT_subgroup_size_control", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {"VK_KHR_maintenance4", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES}, {"VK_KHR_zero_initialize_workgroup_memory", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ZERO_INITIALIZE_WORKGROUP_MEMORY_FEATURES},
        {"VK_KHR_shader_terminate_invocation", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TERMINATE_INVOCATION_FEATURES}, {"VK_EXT_inline_uniform_block", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INLINE_UNIFORM_BLOCK_FEATURES},
        {"VK_EXT_pipeline_creation_cache_control", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES}, {"VK_KHR_shader_integer_dot_product", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES},
        {"VK_EXT_4444_formats", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_4444_FORMATS_FEATURES_EXT},
        {"VK_KHR_maintenance5", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR},
        {"VK_EXT_private_data", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES}};   // (VK_EXT_image_robustness: robustImageAccess stays off, as on 1.3)
    uint32_t nxf = sizeof XF / sizeof *XF; featx_t xf[sizeof XF / sizeof *XF]; memset(xf, 0, sizeof xf); VkBaseOutStructure *xs = NULL;
    for (int i = (int)nxf - 1; i >= 0; i--) if (XF[i].ext ? is_on(on, non, XF[i].ext) : !v12) { xf[i].h.sType = XF[i].s; xf[i].h.pNext = xs; xs = &xf[i].h; }
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, xs};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, v13 ? (void *)&f13 : xs};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 ff = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, v12 ? (void *)&f11 : xs};
    vkGetPhysicalDeviceFeatures2(V.pd, &ff);
    // without timeline semaphores (Vulkan 1.1 drivers: the Adreno 618 / 619 of 2021, 512.530) each submission signals a fence of a ring instead (slots_init).
    // DM_VK_X_FENCES=1 (start-up): the fences on a device that has them; with DM_VK_X_BC_CPU=1 below, a device of today stands in for those drivers
    { const char *e = getenv("DM_VK_X_FENCES");
      V.has_timeline = (v12 ? f12.timelineSemaphore : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)[0]) && !(e && atoi(e)); }
    if (!V.has_timeline) VKLOG("no timeline semaphores (Vulkan 1.2 or VK_KHR_timeline_semaphore): submissions signal fences");
    // dynamic rendering is 1.3 or its extension with the feature on; a loaded pointer does not tell, since the loader hands out a trampoline for core functions the driver lacks
    V.has_dynrender = v13 ? f13.dynamicRendering : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES)[0];
    // imageless framebuffers need render pass 2 (gfx_vk_exec.c rp_get): core in 1.2, else its extension
    V.has_draw_count = v12 ? f12.drawIndirectCount : is_on(on, non, "VK_KHR_draw_indirect_count");
    V.has_imageless = v12 ? f12.imagelessFramebuffer : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES)[0] && is_on(on, non, "VK_KHR_create_renderpass2");
    if (!V.has_imageless && !V.has_dynrender) {
        vk_driver_startup_error("The Vulkan device lacks dynamic rendering and imageless framebuffers with render pass 2.");
        die("[vk] device cannot begin render passes");
    }
    if (!v13) VKLOG("Vulkan %u.%u device: %u extensions enabled for the features promoted to 1.2 / 1.3; dynamic rendering %s", VK_API_VERSION_MAJOR(V.props.apiVersion),
                    VK_API_VERSION_MINOR(V.props.apiVersion), npromo, V.has_dynrender ? "yes" : "no (render pass objects only)");
    VkPhysicalDeviceCustomBorderColorFeaturesEXT fcb = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceRobustness2FeaturesEXT fr2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, &fcb};
    VkPhysicalDeviceDepthClipControlFeaturesEXT fdc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT, &fr2};
    VkPhysicalDeviceIndexTypeUint8FeaturesEXT fu8 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT, &fdc};
    VkPhysicalDeviceTransformFeedbackFeaturesEXT fxf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, &fu8};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT fdv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT, &fxf};
    VkPhysicalDeviceFeatures2 fx = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fdv};
    vkGetPhysicalDeviceFeatures2(V.pd, &fx);
    V.has_divisor = div_ext && fdv.vertexAttributeInstanceRateDivisor;
    if (!V.has_divisor) VKLOG("no vertexAttributeInstanceRateDivisor (%s): vertex streams stepping per N > 1 instances are read per instance", div_ext ? div_ext : "no vertex attribute divisor extension");
    else if (div_ext[3] == 'K') {   // the KHR one says whether a draw may start past instance 0 with such a stream (the EXT one always may)
        VkPhysicalDeviceVertexAttributeDivisorPropertiesKHR dvp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &dvp}; vkGetPhysicalDeviceProperties2(V.pd, &p2);
        VKLOG("%svertex streams stepping per N instances: VK_KHR_vertex_attribute_divisor%s", dvp.supportsNonZeroFirstInstance ? "" : "[RED] ",
              dvp.supportsNonZeroFirstInstance ? "" : ", without supportsNonZeroFirstInstance: a draw with such a stream past instance 0 reads elements counted from instance 0");
    }
    // transform feedback (NVN BeginTransformFeedback; gfx_vk_exec.c xfb_*): Xenoblade Chronicles 3 captures particle state with it
    V.has_xfb = fxf.transformFeedback && has_ext(ex, ne, "VK_EXT_transform_feedback"); fxf.geometryStreams = 0;
    fr2.robustBufferAccess2 = 0; fr2.robustImageAccess2 = 0;   // nullDescriptor only: unbound slots read 0 without a dummy
    V.has_custom_border = fcb.customBorderColors && has_ext(ex, ne, "VK_EXT_custom_border_color");
    V.has_robust2 = fr2.nullDescriptor && has_ext(ex, ne, "VK_EXT_robustness2");
    V.has_depth_clip_ctl = fdc.depthClipControl && has_ext(ex, ne, "VK_EXT_depth_clip_control");
    V.has_memory_budget=has_ext(ex,ne,"VK_EXT_memory_budget") && vkGetPhysicalDeviceMemoryProperties2;
    V.has_dtiming = has_ext(ex, ne, "VK_GOOGLE_display_timing");   // frame pacing on the display (gfx_vk_present.c pace_*)
    V.has_depth_bounds = ff.features.depthBounds;
    V.has_independent_blend = ff.features.independentBlend;
    V.has_packed_rgba4 = v13 || (is_on(on,non,"VK_EXT_4444_formats") &&
        featx(xf,nxf,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_4444_FORMATS_FEATURES_EXT)[1]);
    V.has_packed_rgb5 = is_on(on,non,"VK_KHR_maintenance5") &&
        featx(xf,nxf,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR)[0];
    // The core layered-clear vertex shader targets Vulkan 1.2 / SPIR-V 1.5.
    V.has_vertex_layer = v12 && f12.shaderOutputLayer;
    V.has_bc = ff.features.textureCompressionBC; V.has_astc = ff.features.textureCompressionASTC_LDR; V.has_gs = ff.features.geometryShader;
    { const char *e = getenv("DM_VK_X_BC_CPU"); if (e && atoi(e)) V.has_bc = 0; }   // (start-up) BC textures decoded on the CPU as on a device without them (gfx_vk_tex.c bc_decode)
    V.bc_cpu_mask = V.driver_id == VK_DRIVER_ID_MESA_RADV ? radv_test_cpu_mask() : 0;
    if (V.driver_id == VK_DRIVER_ID_MESA_RADV) {
        const char *env = getenv(radv_test_flags[RADV_TEST_BC4_BC3].env);
        char property[PROP_VALUE_MAX] = {0};
        if (!env || !*env)
            __system_property_get(radv_test_flags[RADV_TEST_BC4_BC3].property, property);
        V.radv_bc4_bc3_requested = vk_bc4_carrier_requested(env, property);
    }
    if (V.bc_cpu_mask) VKLOG("selective CPU BC decode mask=%#x (native BC=%d)", V.bc_cpu_mask, V.has_bc);
    V.max_aniso = ff.features.samplerAnisotropy ? fminf(16, V.props.limits.maxSamplerAnisotropy) : 1;
    // subgroups: where the shaders' votes, ballots and shuffles may run; a module whose stage lacks them runs as subgroups of one invocation (gfx_vk_shader.c, spv_one_lane).
    // Turnip lists graphics stages and quad operations only on a GPU with getfiberid (tu_device.cc): the Adreno 7xx have it, the Adreno 650 (a6xx gen3) not (compute alone).
    // DM_VK_SUBGROUP_PIN=<lanes> (start-up): game pipelines' fragment and compute stages run at that subgroup size (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo)
    // where requiredSubgroupSizeStages allows it; by default the driver picks per pipeline (Turnip on Adreno 6xx / 7xx: 64 or 128, only those two stages pinnable)
    { VkPhysicalDeviceSubgroupSizeControlProperties sc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES};
      VkPhysicalDeviceSubgroupProperties sg = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, v13 || has_ext(ex, ne, "VK_EXT_subgroup_size_control") ? (void *)&sc : NULL};
      VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sg}; vkGetPhysicalDeviceProperties2(V.pd, &p2);
      int ctl = v13 ? f13.subgroupSizeControl : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES)[0];   // (enabled below with the rest of the chain)
      V.sg_size = sg.subgroupSize; V.sg_stages = sg.supportedStages; V.sg_ops = sg.supportedOperations; V.sg_quad_all = sg.quadOperationsInAllStages;
      V.sg_min = sc.minSubgroupSize ? sc.minSubgroupSize : sg.subgroupSize; V.sg_max = sc.maxSubgroupSize ? sc.maxSubgroupSize : sg.subgroupSize; V.sg_maxwgs = sc.maxComputeWorkgroupSubgroups;
      uint32_t pinnable = ctl ? sc.requiredSubgroupSizeStages : 0, st = pinnable & (VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT);
      VKLOG("subgroups: size %u (%u-%u), stages %#x, ops %#x, quad all stages %s, pinnable %#x", V.sg_size, V.sg_min, V.sg_max, V.sg_stages, V.sg_ops, V.sg_quad_all ? "yes" : "no", pinnable);
      const char *e = getenv("DM_VK_SUBGROUP_PIN"); uint32_t pin = e ? (uint32_t)atoi(e) : 0;
      if (pin && (!st || (pin & (pin - 1)) || pin < V.sg_min || pin > V.sg_max)) VKLOG("[RED] DM_VK_SUBGROUP_PIN=%u: the device cannot pin fragment or compute shaders to it (sizes %u-%u, pinnable stages %#x): the driver picks", pin, V.sg_min, V.sg_max, pinnable);
      else if (pin) { V.sg_pin_stages = st; V.sg_pin = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, NULL, pin};
                      VKLOG("subgroups: stages %#x pinned to %u lanes (DM_VK_SUBGROUP_PIN)", st, pin); } }
    // enable: everything the shaders may use that the device has
    VkPhysicalDeviceFeatures en = ff.features; en.robustBufferAccess = 0; en.shaderFloat64 = 0;
    V.has_sample_rate = en.sampleRateShading;
    V.has_dual_src_blend = en.dualSrcBlend;
    f12.bufferDeviceAddressCaptureReplay = 0; f12.bufferDeviceAddressMultiDevice = 0;
    featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)[1] = featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)[2] = 0;   // (its extension's: the same two)
    f13.robustImageAccess = 0;
    // The queried 1.3 feature chain is also the enabled device chain.
    V.pipeline_cache_control = v13 && f13.pipelineCreationCacheControl;
    fcb.pNext = NULL; fr2.pNext = V.has_custom_border ? (void *)&fcb : NULL; fdc.pNext = V.has_robust2 ? (void *)&fr2 : (V.has_custom_border ? (void *)&fcb : NULL);
    fu8.pNext = V.has_depth_clip_ctl ? (void *)&fdc : fdc.pNext;
    fxf.pNext = &fu8;
    VkBaseOutStructure *t = ff.pNext; while (t->pNext) t = t->pNext;   // the queried chain (core / promoted features), then the extensions'
    fdv.pNext = V.has_xfb ? (void *)&fxf : (void *)&fu8;
    t->pNext = V.has_divisor ? (VkBaseOutStructure *)&fdv : V.has_xfb ? (VkBaseOutStructure *)&fxf : (VkBaseOutStructure *)&fu8;
    VkPhysicalDeviceFeatures2 enf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, ff.pNext, en};
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, V.qf, 1, &prio};
    uint32_t timing_ext = vk_timing_extensions(caps2, ex, ne, on, non, sizeof on / sizeof *on);
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &enf, 0, 1, &qci, 0, NULL, non + timing_ext, on, NULL};
    VkResult dr = vkCreateDevice(V.pd, &dci, NULL, &V.dev);
    if (dr != VK_SUCCESS && timing_ext) {
        VKLOG("optional timing extensions rejected (%d), retrying original device configuration", dr);
        timing_ext = 0;
        dci.enabledExtensionCount = non;
        dr = vkCreateDevice(V.pd, &dci, NULL, &V.dev);
    }
    vk_driver_startup_check(dr, "Vulkan logical device creation");
    vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)p_vkGetInstanceProcAddr(V.inst, "vkGetDeviceProcAddr");
    V.get_swapchain_timing = timing_ext ? (PFN_vkGetSwapchainTimingPropertiesEXT)
        vkGetDeviceProcAddr(V.dev, "vkGetSwapchainTimingPropertiesEXT") : NULL;
    VKLOG("swapchain timing properties: %s", V.get_swapchain_timing ? "available" : "unavailable");
#define VK_LOADD(f) f = (PFN_##f)vkGetDeviceProcAddr(V.dev, #f); if (!f) f = (PFN_##f)vkGetDeviceProcAddr(V.dev, #f "KHR"); if (!f) f = (PFN_##f)vkGetDeviceProcAddr(V.dev, #f "EXT"); if (!f) f = (PFN_##f)p_vkGetInstanceProcAddr(V.inst, #f);   // a promoted function by its extension's name (Vulkan 1.1 / 1.2 devices)
    VK_DEV_FNS(VK_LOADD)
    if (V.has_dtiming && (!vkGetRefreshCycleDurationGOOGLE || !vkGetPastPresentationTimingGOOGLE)) {
        VKLOG("GOOGLE display timing entry points unavailable, using FIFO without presentation timestamps");
        V.has_dtiming = 0;
    }
    // A driver can report the timeline-semaphore feature (and Vulkan 1.3) and still export no vkWaitSemaphores: the emulator's ranchu / gfxstream driver does
    // (both the device and the instance dispatcher return null for it and for vkGetSemaphoreCounterValue), and the first wait then called address 0
    // (SIGSEGV pc=0, lr=wait_fence+0x70, thread 'dm-vk-complete', South Park: The Stick of Truth). The feature query is not proof the entry points load:
    // without them the fence ring is used for both the submit and the wait, which V.has_timeline decides.
    if (V.has_timeline && (!vkWaitSemaphores || !vkGetSemaphoreCounterValue)) {
        VKLOG("[vk] timeline semaphores reported but vkWaitSemaphores / vkGetSemaphoreCounterValue did not load: submissions signal fences");
        V.has_timeline = 0;
    }
    { void vk_dq_init(void); vk_dq_init(); }   // DM_VK_MT_REPLAY: the vkCmd* calls through the recorder thread (gfx_vk_dq.c)
    vkGetDeviceQueue(V.dev, V.qf, 0, &V.q);
    size_t dn = pcache_load(); free(ex);
    VKLOG("%s, Vulkan %u.%u, driver %#x; timeline semaphores %s, BC %s, ASTC %s, geometry shaders %s, nullDescriptor %s, custom border colours %s, depth clip control %s, transform feedback %s; pipeline cache %zu bytes",
          V.props.deviceName, VK_API_VERSION_MAJOR(V.props.apiVersion), VK_API_VERSION_MINOR(V.props.apiVersion), V.props.driverVersion, V.has_timeline ? "yes" : "no (fences)",
          V.has_bc ? "yes" : "no (decoded on the CPU)", V.has_astc ? "yes" : "no", V.has_gs ? "yes" : "no", V.has_robust2 ? "yes" : "no", V.has_custom_border ? "yes" : "no", V.has_depth_clip_ctl ? "yes" : "no", V.has_xfb ? "yes" : "no", dn);
    if (mem_diag_on()) VKLOG("[memdiag] enabled storage-image features: extended-formats %s, read-without-format %s, write-without-format %s",
        en.shaderStorageImageExtendedFormats ? "yes" : "no", en.shaderStorageImageReadWithoutFormat ? "yes" : "no", en.shaderStorageImageWriteWithoutFormat ? "yes" : "no");
    slots_init();
    completion_start();
    zcf_pressure_start();
    memlog_start();
    { void crash_handlers_check(const char *when); crash_handlers_check("after the Vulkan device was made"); }   // (again at present 600, gfx_vk_present.c: the shader compiler loads with the first pipelines)
    vk_driver_track_startup(0);
}
const void *vk_sg_pin(VkShaderStageFlagBits stage, const uint32_t *local) {
    if (!(V.sg_pin_stages & stage)) return NULL;
    // a compute workgroup must fit in maxComputeWorkgroupSubgroups subgroups of the pinned size (VUID-VkPipelineShaderStageCreateInfo-pNext-02756): a larger one keeps the driver's size
    if (local && (uint64_t)local[0] * local[1] * local[2] > (uint64_t)V.sg_pin.requiredSubgroupSize * V.sg_maxwgs) return NULL;
    return &V.sg_pin;
}

// ---------------- memory pools ----------------
// DARK SOULS: REMASTERED made more than 4,096 pools within 3 s of boot (FromSoftware's engine gives many resources a small pool of its own: 0x1000, 0x12000 bytes), which stopped it
// with "too many memory pools"; the index (g_pool_ord) is 16-bit, so up to 65,535
#define MAXPOOL 32768
static vkpool_t g_pool[MAXPOOL]; static int g_npool; static unsigned g_nshadow_pool; // protected by g_pool_mu
static pthread_rwlock_t g_pool_mu = PTHREAD_RWLOCK_INITIALIZER;
static uint32_t g_pool_gen;   // bumped under the write lock when a pool is added or removed: vk_pool_of's per-thread cache holds while it is unchanged
// g_pool's indices by lo, remade under the write lock whenever a pool is added or removed: vk_pool_of searches it. A linear scan of g_pool behind the per-thread
// cache was 18% of the profiler's samples of Super Mario Bros. Wonder's replay in its first level (a draw looks up more pools than the cache holds); with the
// search its world map's replay took 4.2 ms a frame instead of 4.6-4.9
static uint16_t g_pool_ord[MAXPOOL];
// Sorted by dense-table slot so overlapping copied pools retain their
// previous upload and merge order after a swap removal.
static uint16_t g_pool_shadow[MAXPOOL];
static void pool_shadow_add(int slot) {
    unsigned i = g_nshadow_pool++;
    while (i && g_pool_shadow[i - 1] > slot) {
        g_pool_shadow[i] = g_pool_shadow[i - 1];
        --i;
    }
    g_pool_shadow[i] = (uint16_t)slot;
}
static void pool_shadow_remove(int slot) {
    unsigned i = g_nshadow_pool;
    while (i && g_pool_shadow[i - 1] > slot) --i;
    assert(i && g_pool_shadow[i - 1] == slot);
    --g_nshadow_pool;
    memmove(g_pool_shadow + i - 1, g_pool_shadow + i,
            (g_nshadow_pool + 1 - i) * sizeof g_pool_shadow[0]);
}
enum { POOL_SPAN_BLOCK = 32 };
// Conservative bounds of dense-table blocks, protected by g_pool_mu. Keep
// table order (including duplicate starts) and test exact overlap on a hit.
static struct { uint64_t lo, hi; } g_pool_span[(MAXPOOL + POOL_SPAN_BLOCK - 1) / POOL_SPAN_BLOCK];
static void pool_span_append(int k) {
    int b = k / POOL_SPAN_BLOCK;
    if (k % POOL_SPAN_BLOCK == 0) { g_pool_span[b].lo = g_pool[k].lo; g_pool_span[b].hi = g_pool[k].hi; }
    else {
        if (g_pool[k].lo < g_pool_span[b].lo) g_pool_span[b].lo = g_pool[k].lo;
        if (g_pool[k].hi > g_pool_span[b].hi) g_pool_span[b].hi = g_pool[k].hi;
    }
}
static void pool_span_rebuild(int b) {
    int first = b * POOL_SPAN_BLOCK, last = first + POOL_SPAN_BLOCK;
    if (last > g_npool) last = g_npool;
    g_pool_span[b].lo = UINT64_MAX; g_pool_span[b].hi = 0;
    for (int k = first; k < last; k++) pool_span_append(k);
}
// After the dense-table swap/removal: only the destination and former tail
// blocks can change, so maintenance examines at most two bounded blocks.
static void pool_span_removed(int k) {
    int b = k / POOL_SPAN_BLOCK, tail = g_npool / POOL_SPAN_BLOCK;
    pool_span_rebuild(b);
    if (tail != b) pool_span_rebuild(tail);
}
static inline int pool_overlap_next(int j, uint64_t lo, uint64_t hi) {
    while (j < g_npool) {
        int b = j / POOL_SPAN_BLOCK, end = (b + 1) * POOL_SPAN_BLOCK;
        if (end > g_npool) end = g_npool;
        if (g_pool_span[b].lo >= hi || g_pool_span[b].hi <= lo) { j = end; continue; }
        for (; j < end; j++) {
            if (g_pool[j].lo < hi && g_pool[j].hi > lo) return j;
        }
    }
    return g_npool;
}
// The index kept in order one pool at a time (sorting it whole at every add is O(n log n) a pool, which thousands of pools made slow): pool k (just appended) goes in at its place
static void pool_ord_insert(int k) {
    int lo = 0, hi = k; uint64_t a = g_pool[k].lo;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_pool[g_pool_ord[m]].lo <= a) lo = m + 1; else hi = m; }
    memmove(g_pool_ord + lo + 1, g_pool_ord + lo, (size_t)(k - lo) * sizeof *g_pool_ord); g_pool_ord[lo] = (uint16_t)k;
}
// Locate a specific index inside its equal-address run. The pool table
// must still contain both original entries, under the write lock.
static int pool_ord_find(int k) {
    uint64_t a = g_pool[k].lo;
    int lo = 0, hi = g_npool;
    while (lo < hi) { int m = lo + (hi-lo)/2; if (g_pool[g_pool_ord[m]].lo < a) lo = m+1; else hi = m; }
    for (; lo < g_npool && g_pool[g_pool_ord[lo]].lo == a; ++lo)
        if (g_pool_ord[lo] == k) return lo;
    return -1;
}
// Remove the index before swapping the last pool into its place. Preserve
// the exact relative order of every surviving entry, including equal keys.
static void pool_ord_remove(int i) {
    int last = g_npool-1, pos = pool_ord_find(i);
    int moved = i == last ? pos : pool_ord_find(last);
    if (pos < 0 || moved < 0) die("[vk] pool address index inconsistent");
    if (i != last) g_pool_ord[moved] = (uint16_t)i;
    memmove(g_pool_ord + pos, g_pool_ord + pos + 1, (size_t)(last-pos) * sizeof *g_pool_ord);
}
static int recv_fds(int sock, int *fds, int max) {
    char data[4096], ctl[CMSG_SPACE(sizeof(int) * 16)]; struct iovec iov = {data, sizeof data};
    struct msghdr m = {0}; m.msg_iov = &iov; m.msg_iovlen = 1; m.msg_control = ctl; m.msg_controllen = sizeof ctl;
    if (recvmsg(sock, &m, 0) < 0) return -1;
    int n = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            for (size_t i = 0; i < (c->cmsg_len - CMSG_LEN(0)) / sizeof(int) && n < max; i++) fds[n++] = ((int *)CMSG_DATA(c))[i];
    return n;
}
static const VkBufferUsageFlags POOL_USAGE0 = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
#define POOL_USAGE (POOL_USAGE0 | (V.has_xfb ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT : 0))   // any pool range may be a transform feedback buffer
static VkResult pool_copied_alloc(vkpool_t *p, uint64_t size, int cached) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer b; VkResult r = vkCreateBuffer(V.dev, &bi, NULL, &b); if (r) return r;
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req);
    uint32_t type = vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        (cached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT), 0);
    if (type == UINT32_MAX) { vkDestroyBuffer(V.dev, b, NULL); return VK_ERROR_FEATURE_NOT_PRESENT; }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type};
    VkDeviceMemory m; r = vkAllocateMemory(V.dev, &ai, NULL, &m);
    if (r) { vkDestroyBuffer(V.dev, b, NULL); return r; }
    void *map; r = vkBindBufferMemory(V.dev, b, m, 0);
    if (!r) r = vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &map);
    if (r) { vkDestroyBuffer(V.dev, b, NULL); vkFreeMemory(V.dev, m, NULL); return r; }
    p->buf = b; p->mem = m; p->shadow = map; p->allocation_bytes = req.size;
    p->noncoherent = !(V.mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    mem_diag_pool(size, req.memoryTypeBits, type); return VK_SUCCESS;
}
static void pool_cache_sync(vkpool_t *p, int invalidate, uint64_t lo, uint64_t hi) {
    if (!p->noncoherent) return;
    // Each pool owns/maps its allocation; round cache ranges out to whole atoms.
    VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, p->mem, 0, VK_WHOLE_SIZE};
    uint64_t atom = V.props.limits.nonCoherentAtomSize, size = p->hi - p->lo;
    range.offset = lo - lo % atom;
    uint64_t pad = (atom - hi % atom) % atom;
    // Use the allocation's end at the pool tail; subtract before rounding to avoid overflow.
    if (hi < size && pad < size - hi) range.size = hi + pad - range.offset;
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
    if (invalidate) { VKCHK(vkInvalidateMappedMemoryRanges(V.dev, 1, &range)); }
    else { VKCHK(vkFlushMappedMemoryRanges(V.dev, 1, &range)); }
    if (diag) mem_diag_note(invalidate ? 4 : 3, t, range.size == VK_WHOLE_SIZE ? p->hi - p->lo - range.offset : range.size);
}
// Freed zero-copy pools' buffers, kept for the next pool of the same size (DM_VK_POOL_REUSE=0 turns it off): a pool made from one skips the hardware buffer's
// allocation (a binder call to the allocator service) and the driver's import, which took Pokémon Scarlet's three loading threads ~130 + ~100 ms each while a thrown
// ball's capture assets load (they drop old pools as they make new ones; the game waits on them, frames of 100-220 ms), and a pool dropped from a game thread no longer
// waits for the GPU. An entry is taken only once the GPU has passed the submission open or next when
// it was kept; the oldest the GPU is done with make room
typedef struct { AHardwareBuffer *ahb; VkBuffer buf; VkDeviceMemory mem; uint64_t size, fence, allocation_bytes; } zcfree_t;
enum { ZCF_N = 128 };
#define ZCF_BYTES (384ull << 20)
static zcfree_t g_zcf[ZCF_N]; static int g_nzcf; static uint64_t g_zcf_bytes; static pthread_mutex_t g_zcf_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_zcf_pending_bytes; static int g_zcf_pending_count; // Vulkan allocationSize, charged until destruction
static uint64_t g_zcf_hit, g_zcf_miss, g_zcf_kept;   // under g_zcf_mu (the pool line)
static vk_pool_reuse_observation g_zcf_observation;
static _Atomic uint64_t g_zcf_budget = ZCF_BYTES;   // reduced by the pressure monitor, never during a GPU submit
uint64_t mtl_last_fence(void);
static uint64_t pool_retire_fence(void);
static _Atomic uint64_t g_pool_retiring_bytes;
static void pool_defer_free_buffer(VkBuffer buf, VkDeviceMemory mem, uint64_t allocation_bytes);
static int zcf_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_POOL_REUSE"); v = !(e && !atoi(e)); } return v; }
typedef struct { zcfree_t entry; int charged; } zcf_retired;
static void zcf_defer_free(const zcfree_t *e,int charged);
static void zcf_free_now(const zcfree_t *e) { vkDestroyBuffer(V.dev, e->buf, NULL); vkFreeMemory(V.dev, e->mem, NULL); AHardwareBuffer_release(e->ahb); }
static void zcf_destroy_retired(zcf_retired *r) {
    zcf_free_now(&r->entry);
    if (r->charged) {
        pthread_mutex_lock(&g_zcf_mu);
        g_zcf_pending_bytes -= r->entry.allocation_bytes;
        --g_zcf_pending_count;
        pthread_mutex_unlock(&g_zcf_mu);
    }
    free(r);
}
static int zcf_take(uint64_t size, zcfree_t *out) {
    if (!zcf_on()) return 0;
    uint64_t done = vk_fence_done(); int r = 0;
    pthread_mutex_lock(&g_zcf_mu);
    int entries = g_nzcf, same_size = 0;
    for (int i = 0; i < g_nzcf; i++) if (g_zcf[i].size == size) {
        same_size = 1;
        if (g_zcf[i].fence > done) continue;
        *out = g_zcf[i]; memmove(g_zcf + i, g_zcf + i + 1, (size_t)(g_nzcf - i - 1) * sizeof *g_zcf); g_nzcf--; g_zcf_bytes -= out->allocation_bytes; r = 1; break; }
    vk_pool_observe_take(&g_zcf_observation,r,entries,same_size);
    if (r) g_zcf_hit++; else g_zcf_miss++;
    pthread_mutex_unlock(&g_zcf_mu);
    return r;
}
static int zcf_put(AHardwareBuffer *ahb, VkBuffer buf, VkDeviceMemory mem, uint64_t size, uint64_t allocation_bytes) {
    if (!zcf_on() || !allocation_bytes || allocation_bytes < size) return 0;
    zcfree_t entry = {ahb, buf, mem, size, pool_retire_fence(), allocation_bytes}, victim = {0};
    uint64_t done = vk_fence_done();
    pthread_mutex_lock(&g_zcf_mu);
    uint64_t budget = atomic_load_explicit(&g_zcf_budget, memory_order_relaxed);
    if (!budget || allocation_bytes > budget / 4) {
        vk_pool_observe_put(&g_zcf_observation,budget,allocation_bytes,0,0);
        pthread_mutex_unlock(&g_zcf_mu);
        return 0;
    }
    // Queued and destroying victims still occupy memory. Do not admit a
    // replacement against bytes that the worker has not released yet.
    int kept = g_nzcf + g_zcf_pending_count < ZCF_N &&
        g_zcf_pending_bytes <= budget && g_zcf_bytes <= budget - g_zcf_pending_bytes &&
        allocation_bytes <= budget - g_zcf_pending_bytes - g_zcf_bytes;
    if (!kept && !g_zcf_pending_count) {
        // Evict at most one completed victim for a future admission.
        // This call rejects the new buffer; its ordinary retirement path
        // remains responsible for it.
        uint64_t excess = g_zcf_bytes + allocation_bytes > budget ? g_zcf_bytes + allocation_bytes - budget : 0;
        for (int i = 0; i < g_nzcf; ++i) {
            if (g_zcf[i].fence > done || g_zcf[i].allocation_bytes < excess) continue;
            victim = g_zcf[i];
            memmove(g_zcf + i, g_zcf + i + 1, (size_t)(g_nzcf - i - 1) * sizeof *g_zcf);
            --g_nzcf;
            g_zcf_bytes -= victim.allocation_bytes;
            g_zcf_pending_bytes += victim.allocation_bytes;
            ++g_zcf_pending_count;
            break;
        }
    }
    if (kept) {
        g_zcf[g_nzcf++] = entry;
        g_zcf_bytes += allocation_bytes;
        ++g_zcf_kept;
    }
    vk_pool_observe_put(&g_zcf_observation,budget,allocation_bytes,kept,victim.buf!=VK_NULL_HANDLE);
    pthread_mutex_unlock(&g_zcf_mu);
    if (victim.buf) zcf_defer_free(&victim,1);
    return kept;
}
// Only idle buffers whose last GPU use has completed can leave the reuse
// cache. Transfer ownership and the budget charge under the cache lock.
// The ordered worker releases backing only after preceding view retirements.
static void zcf_trim_to(uint64_t budget) {
    if (!zcf_on()) return;
    zcfree_t old[ZCF_N]; int n = 0; uint64_t bytes = 0;
    uint64_t done = vk_fence_done();
    pthread_mutex_lock(&g_zcf_mu);
    for (int i = 0; i < g_nzcf && g_zcf_bytes > budget;) {
        if (g_zcf[i].fence > done) { i++; continue; }
        old[n++] = g_zcf[i]; bytes += g_zcf[i].allocation_bytes;
        g_zcf_bytes -= g_zcf[i].allocation_bytes;
        g_zcf_pending_bytes += g_zcf[i].allocation_bytes;
        ++g_zcf_pending_count;
        memmove(g_zcf + i, g_zcf + i + 1, (size_t)(g_nzcf - i - 1) * sizeof *g_zcf);
        g_nzcf--;
    }
    pthread_mutex_unlock(&g_zcf_mu);
    for (int i = 0; i < n; i++) zcf_defer_free(&old[i],1);
    if (n) VKLOG("[mem] Vulkan pool reuse cache: queued %d completed buffers (%.1f MB) for retirement under pressure",
                 n, bytes / 1048576.0);
}
// This monitor runs off the replay/present/allocator threads. Android may
// terminate the process without vkAllocateMemory reporting OOM: MemAvailable
// is a better system-wide pressure signal than MemFree. Never wait for fences
// here; in-flight buffers remain until a later pass observes their completion.
// Pressure sampling is off the present thread. A short trylock copies the
// coherent sample; a busy monitor is treated as unknown, not a wait.
static dm_quality_recovery quality_recovery=DM_QUALITY_RECOVERY_INIT;
int vk_quality_recovery_try(unsigned hold_ms) {
    return dm_quality_recovery_claim(&quality_recovery,mem_diag_ns(),hold_ms);
}
int vk_quality_recovery_temporal_begin(void) {
    return dm_quality_recovery_temporal_begin(&quality_recovery,mem_diag_ns());
}
void vk_quality_recovery_temporal_finish(int submitted) {
    dm_quality_recovery_temporal_finish(&quality_recovery,mem_diag_ns(),submitted?4000:0);
}
int vk_quality_recovery_staged_begin(void) {
    return dm_quality_recovery_staged_begin(&quality_recovery,mem_diag_ns());
}
void vk_quality_recovery_staged_finish(void) {
    dm_quality_recovery_staged_finish(&quality_recovery);
}
int vk_quality_recovery_fg_begin(void) {
    return dm_quality_recovery_fg_begin(&quality_recovery,mem_diag_ns());
}
void vk_quality_recovery_fg_cancel(void) {
    dm_quality_recovery_cancel(&quality_recovery,DM_RECOVERY_FG);
}
void vk_quality_recovery_temporal_cancel(void) {
    dm_quality_recovery_cancel(&quality_recovery,DM_RECOVERY_TEMPORAL);
}
void vk_quality_recovery_hold(unsigned hold_ms) {
    dm_quality_recovery_hold(&quality_recovery,mem_diag_ns(),hold_ms);
}
void vk_quality_recovery_fg_busy(int busy) {
    dm_quality_recovery_fg_busy(&quality_recovery,busy);
}
static pthread_mutex_t fg_pressure_mu=PTHREAD_MUTEX_INITIALIZER;
static dm_fg_pressure fg_pressure;
static dm_fg_heap_snapshot fg_heaps;
dm_fg_heap_snapshot vk_fg_heap_snapshot(void) {
    dm_fg_heap_snapshot s={.thermal=-1};
    if(!pthread_mutex_trylock(&fg_pressure_mu)) {
        s=fg_heaps;
        pthread_mutex_unlock(&fg_pressure_mu);
    }
    return s;
}
dm_fg_pressure_report vk_fg_pressure_snapshot(void) {
    dm_fg_pressure s={.thermal=-1};
    if(!pthread_mutex_trylock(&fg_pressure_mu)){
        s=fg_pressure;
        pthread_mutex_unlock(&fg_pressure_mu);
    }
    return dm_fg_pressure_describe(&s,mem_diag_ns());
}
uint64_t vk_fg_transition_cap(int upward) {
    dm_fg_pressure_report r=vk_fg_pressure_snapshot();
    return upward?r.up_cap:r.down_cap;
}
static uint64_t fg_heap_available(dm_fg_heap_snapshot *s) {
    if(!V.has_memory_budget)return 0;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,.pNext=&budget};
    vkGetPhysicalDeviceMemoryProperties2(V.pd,&p);
    if(p.memoryProperties.memoryHeapCount>DM_FG_MAX_HEAPS)return 0;
    s->count=p.memoryProperties.memoryHeapCount;
    for(unsigned i=0;i<s->count;i++) {
        s->budget[i]=budget.heapBudget[i];s->usage[i]=budget.heapUsage[i];
    }
    // LSFG selects device-local images and coherent host-visible uniforms.
    // Use the smallest headroom of any eligible heap, rather than summing
    // heaps which may describe the same physical RAM on a mobile GPU.
    uint64_t free_bytes=UINT64_MAX;int found=0;
    for(uint32_t i=0;i<p.memoryProperties.memoryTypeCount;i++){
        VkMemoryType t=p.memoryProperties.memoryTypes[i];
        VkMemoryPropertyFlags host=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if(!(t.propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && (t.propertyFlags&host)!=host)continue;
        if(t.heapIndex>=p.memoryProperties.memoryHeapCount)return 0;
        s->eligible|=1u<<t.heapIndex;
        uint64_t head=dm_fg_heap_headroom(s,t.heapIndex);
        if(head<free_bytes)free_bytes=head;
        found=1;
    }
    return found?free_bytes:0;
}
// Worker-only refresh before reserved construction, after any retired
// graph was freed. Thermal freshness remains tied to the monitor sample.
dm_fg_heap_snapshot vk_fg_heap_refresh(void) {
    dm_fg_heap_snapshot s=vk_fg_heap_snapshot();
    if(!s.sampled_ns)return s;
    s.os_available=0;
    FILE *f=fopen("/proc/meminfo","r");
    if(f) {
        vk_pool_meminfo mem={0};
        if (vk_pool_meminfo_read(f,&mem) && mem.available<=UINT64_MAX/1024)
            s.os_available=mem.available*1024;
        fclose(f);
    }
    s.count=s.eligible=0;
    memset(s.budget,0,sizeof s.budget);memset(s.usage,0,sizeof s.usage);
    (void)fg_heap_available(&s);
    return s;
}
static int fg_thermal_status(void) {
    // Dynamic lookup keeps older Android API levels supported. The pressure
    // monitor owns this process-lifetime manager, no JNI or sysfs guessing.
    static int tried;static void *manager;
    static int (*status)(void *);
    if(!tried){
        tried=1;
        void *lib=dlopen("libandroid.so",RTLD_NOW|RTLD_LOCAL);
        if(lib){
            // AThermal_acquireManager takes no arguments.
            void *(*get_manager)(void)=(void *(*)(void))dlsym(lib,"AThermal_acquireManager");
            status=(int (*)(void *))dlsym(lib,"AThermal_getCurrentThermalStatus");
            if(get_manager&&status)manager=get_manager();
        }
    }
    if(!manager || !status)return -1;
    int s=status(manager);return s>=0&&s<=6?s:-1;
}
static void fg_pressure_publish(uint64_t available_kb, int thermal) {
    extern int dm_fg_adaptive_auto_selected(void);
    extern int vk_pass_dump_user_active(void);
    if(!dm_fg_adaptive_auto_selected()&&!vk_pass_dump_user_active()&&dm_spatial_mode()!=SP_SGSR2)return;
    dm_fg_heap_snapshot heaps={.sampled_ns=mem_diag_ns(),
        .os_available=available_kb<=UINT64_MAX/1024?available_kb*1024:0,
        .thermal=thermal};
    uint64_t available=fg_heap_available(&heaps);
    dm_fg_pressure s={.sampled_ns=heaps.sampled_ns,.os_available=heaps.os_available,
        .heap_available=available,.thermal=heaps.thermal};
    pthread_mutex_lock(&fg_pressure_mu);fg_pressure=s;fg_heaps=heaps;pthread_mutex_unlock(&fg_pressure_mu);
}
static void slab_pressure_trim(int critical);
static void *zcf_pressure_main(void *unused) {
    int trim=(int)(uintptr_t)unused; crash_thread_init();
    vk_pool_recovery recovery={0};
    char sgpu_path[1024]={0}; int sgpu_probed=0;
    extern int vk_pass_dump_user_active(void);
    extern void dm_perf_thermal_sample(int status, int64_t now_ns);
    extern void dm_perf_task_sample(void);
    dm_perf_task_sample();
    for (;;) {
        sleep(2);
        int thermal = fg_thermal_status();
        dm_perf_thermal_sample(thermal, (int64_t)mem_diag_ns());
        dm_perf_task_sample();
        FILE *f = fopen("/proc/meminfo", "r");
        if (!f) {
            atomic_store_explicit(&g_bc_low_ns,0,memory_order_release);
            recovery=(vk_pool_recovery){0}; if (trim) slab_pressure_trim(0); continue;
        }
        vk_pool_meminfo mem={0};
        int valid=vk_pool_meminfo_read(f,&mem);
        fclose(f);
        uint64_t available=valid?mem.available:0,total=valid?mem.total:0;
        fg_pressure_publish(total?available:0, thermal);
        // Sample only while capturing, on the Samsung RADV device.
        // Missing/denied sysfs nodes are not a reason to request root.
        if (V.props.vendorID==0x144d && V.driver_id==VK_DRIVER_ID_MESA_RADV &&
            vk_pass_dump_user_active()) {
            if (!sgpu_probed) {
                sgpu_probed=1;
                if (!vk_sgpu_freq_find("/sys/class/devfreq",sgpu_path,sizeof sgpu_path))
                    VKLOG("[perf] SGPU_FREQ unavailable (no readable identified devfreq node)");
            }
            if (sgpu_path[0]) {
                uint64_t cur=vk_sgpu_freq_read(sgpu_path,"cur_freq");
                uint64_t min=vk_sgpu_freq_read(sgpu_path,"min_freq");
                uint64_t max=vk_sgpu_freq_read(sgpu_path,"max_freq");
                VKLOG("[perf] SGPU_FREQ monotonic_ns=%llu cur_hz=%llu min_hz=%llu max_hz=%llu valid=%d",
                      (unsigned long long)mem_diag_ns(),(unsigned long long)cur,
                      (unsigned long long)min,(unsigned long long)max,cur!=0);
            }
        }
        // All devices allocate upload scratch; keep the same pressure
        // sample available to native and CPU-decoded BC paths.
        uint64_t now = mem_diag_ns();
        uint64_t low_stamp=nx_bc_pressure_stamp(available,valid,now);
        atomic_store_explicit(&g_bc_available_kb, valid ? available : 0, memory_order_relaxed);
        atomic_store_explicit(&g_bc_low_ns, low_stamp, memory_order_release);
        if (!V.has_bc || V.bc_cpu_mask) {
            bc_img_blocks_pressure(nx_bc_pressure_fresh(low_stamp,now),1);
        } else if (trim && valid && !vk_pool_reuse_budget_bytes(available,total)) {
            // Native BC still uses these general Vulkan image slabs. Under
            // critical pressure reclaim completely empty blocks as well.
            bc_img_blocks_pressure(1,0);
        }
        // Invalid observations break the consecutive recovery window; a
        // valid zero-available sample must immediately tighten the idle budget.
        if (!trim || !valid) { recovery=(vk_pool_recovery){0}; if (trim) slab_pressure_trim(0); continue; }
        uint64_t budget = vk_pool_reuse_budget_update(&recovery,
            atomic_load_explicit(&g_zcf_budget,memory_order_relaxed),available,total);
        pthread_mutex_lock(&g_zcf_mu);
        uint64_t prior = atomic_exchange_explicit(&g_zcf_budget, budget, memory_order_relaxed);
        pthread_mutex_unlock(&g_zcf_mu);
        if (budget < ZCF_BYTES) zcf_trim_to(budget);
        slab_pressure_trim(budget == 0);
        if (budget != prior)
            VKLOG("[mem] Vulkan pool reuse budget: %.0f -> %.0f MB (available %.0f / physical %.0f MB)",
                  prior / 1048576.0, budget / 1048576.0, available / 1024.0, total / 1024.0);
    }
    return NULL;
}
static void zcf_pressure_start(void) {
    const char *e = getenv("DM_VK_POOL_PRESSURE_TRIM");
    int trim=!(e&&!atoi(e));
    if(!trim)VKLOG("[mem] Vulkan pool pressure trim explicitly disabled (adaptive pressure sampling remains available)");
    pthread_t t;
    if (pthread_create(&t, NULL, zcf_pressure_main, (void *)(uintptr_t)trim))
        VKLOG("[RED] Vulkan pool pressure monitor could not start");
    else pthread_detach(t);
}
// Small pools take a slot of a slab (DM_VK_POOL_SLABS=0 turns it off): one hardware buffer allocated and imported once, its slots mapped at the pools' addresses
// (its dma-buf mmapped at the slot's offset) and bound at the slot's offset (vkpool_t.boff). A hardware buffer of its own cost a 48 KB pool ~170 us to allocate (a binder
// call to the allocator service) and ~180 us to import on an AYN Thor, Turnip and Qualcomm's driver alike, ~0.9 ms a pool with the mappings, and Pokémon Scarlet makes
// ~1,000 pools of 4-256 KB a second while a thrown ball's capture assets load (1,500 a second while a save loads): its loading threads spent ~0.5 s a throw on them while
// the game waited, in frames of 100-190 ms. Neither driver offers VK_EXT_external_memory_host, which would take the game's own pages. Slots are 1, 2, 3, 4, 6, 8 ... 64 pages
// (at most 50% larger than the pool), 64 a slab, between 2 and 8 MB; slabs are retained for reuse unless sustained critical pressure permits retirement, and a freed slot is taken again once the GPU has
// passed the submission open or next when it was freed
#define SLAB_POOL_MAX (256ull << 10)
static const uint32_t SLAB_PAGES[] = {1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64};
enum { SLAB_NCLS = sizeof SLAB_PAGES / sizeof *SLAB_PAGES, SLAB_SLOTS = 512 };
typedef struct slab_t { struct slab_t *next; AHardwareBuffer *ahb; int fd; uint8_t *map; VkBuffer buf; VkDeviceMemory mem; uint64_t slot_bytes, allocation_bytes, blocked_until; uint32_t nslot, nfree, idle_observations;
                        uint64_t bits[SLAB_SLOTS / 64], fence[SLAB_SLOTS]; } slab_t;   // bits: 1 = slot free; fence: the submission the GPU must have passed before it is taken
static slab_t *g_slab[SLAB_NCLS]; static pthread_mutex_t g_slab_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_slab_used, g_slab_bytes;   // slot placements and total Vulkan allocation size (under g_slab_mu)
static int slab_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_POOL_SLABS"); v = !(e && !atoi(e)); } return v; }
static slab_t *slab_new(int c) {   // a slab of class c, allocated and imported (no lock held)
    uint64_t sb = (uint64_t)SLAB_PAGES[c] << 12; uint32_t n = 64;
    if (sb * n < (2u << 20)) n = (uint32_t)((2u << 20) / sb); if (sb * n > (8u << 20)) n = (uint32_t)((8u << 20) / sb); if (n > SLAB_SLOTS) n = SLAB_SLOTS;
    uint64_t size = sb * n; slab_t *s = calloc(1, sizeof *s); if (!s) return NULL;
    s->slot_bytes = sb; s->nslot = s->nfree = n; s->fd = -1;
    AHardwareBuffer_Desc d = {(uint32_t)size, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    if (AHardwareBuffer_allocate(&d, &s->ahb)) { free(s); return NULL; }
    int sv[2], fds[16], nfd = -1;
    if (!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) {
        if (!AHardwareBuffer_sendHandleToUnixSocket(s->ahb, sv[0])) nfd = recv_fds(sv[1], fds, 16);
        close(sv[0]); close(sv[1]);
    }
    if (nfd >= 1) { s->fd = fds[0]; for (int i = 1; i < nfd; i++) close(fds[i]); }
    s->map = s->fd >= 0 ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, 0) : MAP_FAILED;
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    int ok = s->map != MAP_FAILED && !vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, s->ahb, &ap) && !vkCreateBuffer(V.dev, &bi, NULL, &s->buf);
    if (ok) {
        VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, s->buf};
        VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded, s->ahb};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, ap.allocationSize, vk_mem_type(ap.memoryTypeBits, 0, 0)};
        ok = !vkAllocateMemory(V.dev, &ai, NULL, &s->mem);
        if (ok && vkBindBufferMemory(V.dev, s->buf, s->mem, 0)) { vkFreeMemory(V.dev, s->mem, NULL); ok = 0; }
        if (!ok) vkDestroyBuffer(V.dev, s->buf, NULL);
    }
    if (!ok) {
        static int said; if (!said++) VKLOG("[RED] memory pool slab of %llu KB could not be made: small pools get hardware buffers of their own", (unsigned long long)(size >> 10));
        if (s->map != MAP_FAILED) munmap(s->map, size); if (s->fd >= 0) close(s->fd); AHardwareBuffer_release(s->ahb); free(s); return NULL;
    }
    s->allocation_bytes = ap.allocationSize;
    for (uint32_t i = 0; i < n; i++) s->bits[i >> 6] |= 1ull << (i & 63);
    return s;
}
static int slab_take(uint64_t size, slab_t **out, uint32_t *slot) {   // 1: a slot of at least size bytes
    if (!slab_on() || size > SLAB_POOL_MAX) return 0;
    uint64_t pages = (size + 4095) >> 12; int c = 0; while (c < SLAB_NCLS && SLAB_PAGES[c] < pages) c++;
    if (c == SLAB_NCLS) return 0;
    {
        pthread_mutex_lock(&g_slab_mu);
        // Sample after acquiring the lock: retirement may have progressed while waiting.
        uint64_t done = vk_fence_done();
        for (slab_t *s = g_slab[c]; s; s = s->next) {
            if (!s->nfree || s->blocked_until > done) continue;
            uint64_t earliest = UINT64_MAX;
            for (uint32_t w = 0; w < (s->nslot + 63) / 64; w++) for (uint64_t b = s->bits[w]; b; b &= b - 1) {
                uint32_t i = w * 64 + (uint32_t)__builtin_ctzll(b);
                if (s->fence[i] > done) {
                    if (s->fence[i] < earliest) earliest = s->fence[i];
                    continue;
                }
                s->bits[w] &= ~(1ull << (i & 63)); s->nfree--; s->idle_observations = 0; g_slab_used++; pthread_mutex_unlock(&g_slab_mu); *out = s; *slot = i; return 1;
            }
            // All free slots were still busy. Skip the bitmap until one can retire.
            s->blocked_until = earliest;
        }
        pthread_mutex_unlock(&g_slab_mu);
        slab_t *s = slab_new(c); if (!s) return 0;   // every slot taken or still the GPU's: a new slab, made outside the lock
        // Reserve the first slot while the new slab is private. Publication
        // cannot race another caller into consuming the requesting slot.
        s->bits[0] &= ~1ull; s->nfree--;
        pthread_mutex_lock(&g_slab_mu); s->next = g_slab[c]; g_slab[c] = s; g_slab_bytes += s->allocation_bytes; g_slab_used++; pthread_mutex_unlock(&g_slab_mu);
        *out = s; *slot = 0; return 1;
    }
}
static void slab_give(slab_t *s, uint32_t i, uint64_t fence) {
    pthread_mutex_lock(&g_slab_mu); s->fence[i] = fence; s->blocked_until = 0; s->idle_observations = 0; s->bits[i >> 6] |= 1ull << (i & 63); s->nfree++; pthread_mutex_unlock(&g_slab_mu);
}
// Only the ordered retirement worker destroys detached slab backing.
// All slots have already restored guest pages and queued their views.
static void slab_defer_destroy(slab_t *s);
static void slab_pressure_trim(int critical) {
    enum { TRIM_BATCH = 4 };
    slab_t *retired[TRIM_BATCH]; unsigned n = 0;
    pthread_mutex_lock(&g_slab_mu);
    uint64_t done = vk_fence_done();
    for (unsigned c = 0; c < SLAB_NCLS; ++c) {
        slab_t **link = &g_slab[c];
        while (*link) {
            slab_t *s = *link;
            int ready = critical && s->nfree == s->nslot;
            for (uint32_t i = 0; ready && i < s->nslot; ++i)
                if (s->fence[i] > done) ready = 0;
            if (!ready) s->idle_observations = 0;
            else if (s->idle_observations < 2) ++s->idle_observations;
            if (s->idle_observations == 2 && n < TRIM_BATCH) {
                *link = s->next;
                retired[n++] = s;
            } else link = &s->next;
        }
    }
    pthread_mutex_unlock(&g_slab_mu);
    for (unsigned i = 0; i < n; ++i) slab_defer_destroy(retired[i]);
}
static void slab_destroy_retired(slab_t *s) {
    vkDestroyBuffer(V.dev, s->buf, NULL);
    vkFreeMemory(V.dev, s->mem, NULL);
    munmap(s->map, s->slot_bytes * s->nslot);
    close(s->fd);
    AHardwareBuffer_release(s->ahb);
    // Include pending destruction in the slab accounting until driver free.
    pthread_mutex_lock(&g_slab_mu);
    g_slab_bytes -= s->allocation_bytes;
    pthread_mutex_unlock(&g_slab_mu);
    free(s);
}
// The pools inside a lazy pool that pool_back gives its buffer (see "Pools inside pools" below): n ranges [r[2i], r[2i+1]), by address and apart, whose pages stay their own
typedef struct { const uint64_t *r; int n; } zcin_t;
static void zc_next_in(const zcin_t *in, uint64_t a, uint64_t e, uint64_t *lo, uint64_t *hi) {   // the first of them in [a, e), cut to it; none: *lo = *hi = e
    *lo = *hi = e;
    for (int i = 0; in && i < in->n; i++) if (in->r[2 * i + 1] > a && in->r[2 * i] < e) { *lo = in->r[2 * i] > a ? in->r[2 * i] : a; *hi = in->r[2 * i + 1] < e ? in->r[2 * i + 1] : e; return; }
}
static int zc_anon_fill(void *at, size_t n, size_t off, void *ctx);
extern int64_t dm_alias_unmapped(uint64_t addr, size_t n);
static void copy_back(uint8_t *mem,uint64_t size);
// Eager placement owns the guest pages and restores writable anonymous
// mappings; unlike a lazy dirty-tracker swap it must not leave them read-only.
static void zc_restore_writable(uint8_t *mem,uint64_t n,const zcin_t *in) {
    for (uint64_t a=(uintptr_t)mem,e=a+n,lo,hi;a<e;a=hi) {
        zc_next_in(in,a,e,&lo,&hi);
        if(lo>a)copy_back((uint8_t *)(uintptr_t)a,lo-a);
    }
}
// [at, at+n), off bytes into the pool, copied into its buffer, then the buffer's pages mapped over it (also nvn_dirty_swap's fill), but for the pools inside it (in), whose
// pages stay their own: the buffer gets their bytes too. map: the buffer's own mapping (a slab's), else a temporary one is made. 0 on success; -5 / -6: the temporary / a
// fixed mapping failed (the pieces of [at, at+n) mapped before it go back on anonymous pages first, so a failed slice is on no buffer's pages)
typedef struct { int fd; uint64_t off; uint8_t *map; int prot; const zcin_t *in; } zcfill_t;   // off: the pool's offset in the buffer (a slab slot's)
static int zc_fill(void *at, size_t n, size_t off, void *ctx) {
    const zcfill_t *f = ctx; uint64_t o = f->off + off; uint8_t *tmp = f->map ? f->map + o : mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, f->fd, (off_t)o);
    if (tmp == MAP_FAILED) return -5;
    memcpy(tmp, at, n); if (!f->map) munmap(tmp, n);
    for (uint64_t a = (uintptr_t)at, e = a + n, lo, hi; a < e; a = hi) {   // [a, lo): the piece up to the next pool inside it, [lo, hi)
        zc_next_in(f->in, a, e, &lo, &hi);
        if (lo > a && mmap((void *)(uintptr_t)a, lo - a, f->prot, MAP_SHARED | MAP_FIXED, f->fd, (off_t)(o + (a - (uintptr_t)at))) != (void *)(uintptr_t)a) {
            if (a > (uintptr_t)at) {
                if (f->prot & PROT_WRITE) zc_restore_writable(at,a-(uintptr_t)at,f->in);
                else zc_anon_fill(at, a - (uintptr_t)at, 0, (void *)f->in);
            }
            return -6;
        }
    }
    return 0;
}
// lazy: the game runs on, so the pages are replaced under the dirty-page tracker (nvn_dirty_swap: no write lost, 16 MB at a time; 1 = it does not hold them, nothing done;
// 2 = the host wrote into them lately, try later) and mapped read-only for it. done: the bytes from mem now on the buffer's pages, also when it failed part way (a later slice).
// A pool of one slice is swapped whole or not at all, so a slab's slot (SLAB_POOL_MAX) is never left half mapped when it goes back to its slab
static int zc_place(void *mem, size_t len, zcfill_t *f, int lazy, size_t *done) {
    f->prot = lazy ? PROT_READ : PROT_READ | PROT_WRITE;
    if (lazy) return nvn_dirty_swap(mem, len, zc_fill, f, done);
    int rc = zc_fill(mem, len, 0, f); *done = rc ? 0 : len; return rc;
}
// Pages that were a hardware buffer's put back on anonymous memory with their contents, before the buffer is dropped (a lazy pool's swap that failed part way, or an import
// that failed after the copy): left on the dropped buffer, they would stay pinned and, on a Retroid Pocket 5, uncached for the CPU while the game goes on using the memory
static void copy_back(uint8_t *mem, uint64_t size) {   // no game write under it: a pool being made, or one the game has removed
    if (vk_pool_restore_anon_checked(mem, size, dm_alias_unmapped))
        die("[RED] [vk] guest pool restoration failed (%llu bytes, errno %d)",
            (unsigned long long)size, errno);
}
// nvn_dirty_swap's fill: anonymous pages, filled, then moved over [at, at+n) read-only in one call per piece between the pools inside it (ctx: zcin_t, or NULL for none)
static int zc_anon_fill(void *at, size_t n, size_t off, void *ctx) {
    (void)off;
    for (uint64_t a = (uintptr_t)at, e = a + n, lo, hi; a < e; a = hi) {
        zc_next_in(ctx, a, e, &lo, &hi); if (lo == a) continue;
        size_t m = lo - a; void *to = (void *)(uintptr_t)a; uint8_t *tmp = mmap(NULL, m, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tmp == MAP_FAILED) return -5;
        vk_pool_copy_guest(tmp, to, m, dm_alias_unmapped);
        if (mprotect(tmp, m, PROT_READ) || mremap(tmp, m, m, MREMAP_MAYMOVE | MREMAP_FIXED, to) != to) { munmap(tmp, m); return -6; }
    }
    return 0;
}
// [mem, mem+n) back on anonymous pages. lazy: the game is running, so under the tracker as the swap was (nvn_dirty_swap with zc_anon_fill, which may also say try later);
// → a length from mem (vkpool_t left), which mtl_pool_del copies back when the game removes the pool if no later try covered it: 0 when all went back, else n. A put-back
// that stops part way leaves [mem+back, mem+n) on the buffer's pages, and copy_back and pool_back's merge read left from mem, so the slices already back are copied again too
// (anonymous pages copied onto anonymous pages: no harm)
static uint64_t zc_unplace(uint8_t *mem, uint64_t n, int lazy, const zcin_t *in) {   // (in: the pools inside it keep their pages, as in zc_fill)
    if (!n) return 0;
    if (!lazy) { zc_restore_writable(mem,n,in); return 0; }
    size_t back = 0; nvn_dirty_swap(mem, n, zc_anon_fill, (void *)in, &back); return back < n ? n : 0;
}
// Zero copy: the pages of [mem, mem+size) become an AHardwareBuffer's, imported as a VkBuffer (a slab's slot for a small pool, or a kept buffer of a freed pool of that size).
// lazy: a pool given its buffer when the GPU first uses it (pool_back). 0 on success; 1: lazy, and the dirty-page tracker does not hold the pages (nothing done); 2: lazy, and
// the host wrote into them lately (nothing done, try later). On a failure p->left is the bytes from mem still on a dropped buffer's pages (zc_unplace). in: the pools
// inside a lazy one, whose pages stay their own (pool_back; NULL: none); such a pool takes no slab's slot, which would go back to its slab half mapped if a piece failed
static int pool_zero_copy(vkpool_t *p, uint8_t *mem, uint64_t size, int lazy, const zcin_t *in) {
    slab_t *sl; uint32_t si; size_t done = 0;
    // lazy: the tracker's answer before a slab's slot, a kept buffer or a new one is taken. Asked only inside the swap, a pool the host keeps writing into (the game's
    // streaming) cost an allocation of its size, up to 256 MB, on the replay's thread each second it was tried again, and dropping it destroyed a kept buffer another pool
    // could use; try later is not a counted try, so with no limit. (nvn_dirty_swap asks again with each slice's pages BUSY, for a write prepared in between.)
    if (lazy) { int q = nvn_dirty_quiet(mem, size); if (q) return q == 1 || q == 2 ? q : -1; }
    if (!(in && in->n) && slab_take(size, &sl, &si)) {
        uint64_t off = (uint64_t)si * sl->slot_bytes; zcfill_t f = {sl->fd, off, sl->map, 0, NULL};
        int rc = zc_place(mem, size, &f, lazy, &done);
        if (!rc) { p->buf = sl->buf; p->mem = VK_NULL_HANDLE; p->ahb = NULL; p->boff = off; p->slab = sl; p->slot = si; p->zero_copy = 1; return 0; }
        slab_give(sl, si, 0);   // (one slice: nothing of it was swapped)
        if (rc != -5 && rc != -6) return rc == 1 || rc == 2 ? rc : -1;   // the tracker's answer, the same for a buffer of its own
        mem_diag_zc(11, "mmap-fixed slab", size, "errno", errno);   // (the old pages are still there: a buffer of its own)
    }
    AHardwareBuffer_Desc d = {(uint32_t)size, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB,
        AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    if (size > 0xffffffffull) { mem_diag_zc(0, "size", size, "limit", -1); return -1; }
    zcfree_t re; int reuse = zcf_take(size, &re);
    AHardwareBuffer *ahb = reuse ? re.ahb : NULL; int ar = reuse ? 0 : AHardwareBuffer_allocate(&d, &ahb);
    if (ar) { mem_diag_zc(1, "AHardwareBuffer_allocate", size, "return", ar); return -1; }
#define ZC_DROP() do { if (reuse) zcf_defer_free(&re,0); else AHardwareBuffer_release(ahb); } while (0)
    int sv[2]; if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) {
        mem_diag_zc(2, "socketpair", size, "errno", errno); ZC_DROP(); return -1; }
    int fds[16], nfd = -1;
    ar = AHardwareBuffer_sendHandleToUnixSocket(ahb, sv[0]);
    if (!ar) { nfd = recv_fds(sv[1], fds, 16); if (nfd < 1) mem_diag_zc(4, "recv_fds", size, "return", nfd); }
    else mem_diag_zc(3, "AHardwareBuffer_sendHandleToUnixSocket", size, "return", ar);
    close(sv[0]); close(sv[1]);
    if (nfd < 1) { ZC_DROP(); return -1; }
    // copy the pool's current contents into the buffer through a temporary mapping, then put the buffer's pages at the pool's address
    zcfill_t f = {fds[0], 0, NULL, 0, in}; int rc = zc_place(mem, size, &f, lazy, &done);
    if (rc == -5) mem_diag_zc(5, "mmap-temporary", size, "errno", errno);
    else if (rc == -6) mem_diag_zc(6, "mmap-fixed", size, "errno", errno);
    for (int i = 0; i < nfd; i++) close(fds[i]);
    if (rc) { p->left = zc_unplace(mem, done, lazy, in); ZC_DROP(); return rc == 1 || rc == 2 ? rc : -1; }   // (a slice swapped before the failing one goes back first)
#undef ZC_DROP
    if (reuse) { p->buf = re.buf; p->mem = re.mem; p->ahb = ahb; p->allocation_bytes = re.allocation_bytes; p->zero_copy = 1; return 0; }   // imported already
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VkResult vr = vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, ahb, &ap);
    if (vr) mem_diag_zc(7, "vkGetAndroidHardwareBufferPropertiesANDROID", size, "VkResult", vr);
    else if ((vr = vkCreateBuffer(V.dev, &bi, NULL, &p->buf))) { mem_diag_zc(8, "vkCreateBuffer", size, "VkResult", vr); p->buf = VK_NULL_HANDLE; }
    else {
        VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, p->buf};   // the driver requires a dedicated allocation for an imported AHardwareBuffer
        VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded, ahb};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, ap.allocationSize, vk_mem_type(ap.memoryTypeBits, 0, 0)};
        if ((vr = vkAllocateMemory(V.dev, &ai, NULL, &p->mem))) { mem_diag_zc(9, "vkAllocateMemory", size, "VkResult", vr); p->mem = VK_NULL_HANDLE; }
        else if ((vr = vkBindBufferMemory(V.dev, p->buf, p->mem, 0))) { mem_diag_zc(10, "vkBindBufferMemory", size, "VkResult", vr); vkFreeMemory(V.dev, p->mem, NULL); p->mem = VK_NULL_HANDLE; }   // (as slab_new)
        if (vr) { vkDestroyBuffer(V.dev, p->buf, NULL); p->buf = VK_NULL_HANDLE; }
    }
    if (vr) { p->left = zc_unplace(mem, size, lazy, in); AHardwareBuffer_release(ahb); return -2; }   // the pool's pages back off the buffer before it goes
    p->ahb = ahb; p->allocation_bytes = ap.allocationSize; p->zero_copy = 1;
    return 0;
}
// Pools inside pools. A game may make a pool over memory that lies inside another of its pools: Kirby and the Forgotten Land keeps its resource heap (1.4 GB) in one
// pool, loads each model file into it and makes a small pool over the file's vertex data, and its movie player's textures come and go the same way. The inner pool's pages
// are its own buffer's while it lives, and the outer buffer's again when it goes (pool_copy_back): left as anonymous memory, they were no longer the outer buffer's, and
// the next vk_pool_remap_ro of the outer pool put the buffer's pages back there with what they held when the inner pool was made. The game then found files it had loaded
// since in an older state (a model file relocated twice, or not relocated after ResCast: a hang in the SDK's relocation loop, crashes at main+0x506c30 and others, each
// shortly after a movie, whose frames' uploads bring the mprotect count to the defragmenting's threshold). A live inner pool lost its pages the same way, so the outer
// pool is mapped again only around them.
// g_nest_mu: an inner pool is made (its pages mapped, then the entry added) and dropped (the entry removed, then its pages given back) as one step against the outer
// pool's remap. Taken before g_pool_mu; nothing waits on the dirty-page tracking under it (nvn_dirty_defrag calls the remap with its pages busy)
static pthread_mutex_t g_nest_mu = PTHREAD_MUTEX_INITIALIZER;
// Logical ownership is distinct from whether a Vulkan backing was successfully imported.
static int pool_range_within(const vkpool_t *q, const vkpool_t *p) {
    return q->base != p->base && q->end - q->base < p->end - p->base && q->lo < p->hi && q->hi > p->lo;
}
static int pool_within(const vkpool_t *q, const vkpool_t *p) {
    return q->zero_copy && pool_range_within(q,p);
}
// The dma-buf behind a zero-copy pool's pages, whose offset p->boff is p->lo's: a slab's file, or the hardware buffer's (*own: the caller closes it). -1: none
static int pool_fd(const vkpool_t *p, int *own) {
    *own = 0;
    if (!p->zero_copy) return -1;
    if (p->slab) return ((slab_t *)p->slab)->fd;
    int sv[2], fds[16], nfd = -1; if (!p->ahb || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) return -1;
    if (!AHardwareBuffer_sendHandleToUnixSocket(p->ahb, sv[0])) nfd = recv_fds(sv[1], fds, 16);
    close(sv[0]); close(sv[1]);
    for (int k = 1; k < nfd; k++) close(fds[k]);
    if (nfd < 1) return -1;
    *own = 1; return fds[0];
}
// A zero-copy pool's dma-buf mapped again over [mem, mem+len) in one piece per chunk, read-only (nvn_dirty_defrag: the mappings its protection split never merge), but for
// the pools inside it, whose pages stay their own. 0 = done; 1 = nothing mapped (no pool is exactly [mem, mem+len): a pool not whole host pages, whose tracked range is
// rounded up to them; or the first mmap failed); -1 = failed after mapping a part read-only (nvn_dirty_defrag makes the writable pages writable again)
int vk_pool_remap_ro(void *mem, size_t len) {
    int rc = 0, mapped = 0; uint64_t done = 0;
    pthread_mutex_lock(&g_nest_mu);
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool && !rc; i++) {
        vkpool_t *p = &g_pool[i]; if (p->base != (uint64_t)(uintptr_t)mem || p->end - p->base != len) continue;
        if (__atomic_load_n(&p->lazy, __ATOMIC_ACQUIRE)) { done += p->hi - p->lo; continue; }   // no buffer yet: anonymous pages, which the kernel merges again by itself
        if (!p->zero_copy) { if (!p->shadow) { rc = -1; break; } done += p->hi - p->lo; continue; }   // a copied pool: nothing to map again (its protection stays as it is), and done, so defrag stops taking its pages busy
        int own, fd = pool_fd(p, &own); if (fd < 0) { rc = -1; break; }
        for (uint64_t a = p->lo; a < p->hi && !rc; ) {   // [a, lo): the piece up to the next inner pool [lo, hi)
            uint64_t lo = p->hi, hi = p->hi;
            for (int j = 0; j < g_npool; j++) {
                const vkpool_t *q = &g_pool[j]; if (!pool_within(q, p) || q->hi <= a) continue;
                uint64_t ql = q->lo > a ? q->lo : a, qh = q->hi < p->hi ? q->hi : p->hi;
                if (ql < lo) { lo = ql; hi = qh; } else if (ql == lo && qh > hi) hi = qh;
            }
            if (lo > a) { void *at = (void *)(uintptr_t)a; rc = mmap(at, lo - a, PROT_READ, MAP_SHARED | MAP_FIXED, fd, (off_t)(a - p->lo + p->boff)) == at ? 0 : -1; mapped |= !rc; }
            a = hi;
        }
        if (own) close(fd);
        if (!rc) done += p->hi - p->lo;
    }
    pthread_rwlock_unlock(&g_pool_mu);
    pthread_mutex_unlock(&g_nest_mu);
    return !rc && done == len ? 0 : mapped ? -1 : 1;
}
// A pool that goes: its pages take the buffer's contents with them (the game may reuse the memory), as the pages of the pool they lie inside (see "Pools inside pools":
// written into that pool's buffer first, then mapped from it, so the bytes are there at every moment) or else as anonymous memory. p has left the table
static void pool_copy_back(vkpool_t *p) {
    for (uint64_t a = p->lo; a < p->hi; ) {
        uint8_t *mem = (uint8_t *)(uintptr_t)a; uint64_t e = p->hi, next = p->hi; int fd = -1, own = 0; off_t off = 0;
        pthread_rwlock_rdlock(&g_pool_mu);
        const vkpool_t *o = NULL;   // the smallest pool around a
        uint64_t child_end = a;
        for (int j = 0; j < g_npool; j++) {
            const vkpool_t *q = &g_pool[j];
            int child = pool_within(q, p), parent = pool_range_within(p, q);
            if ((!child && !parent) || q->hi <= a) continue;
            if (q->lo > a) { if (q->lo < next) next = q->lo; }
            else if (child) { if (q->hi > child_end) child_end = q->hi; }
            else if (!o || q->end - q->base < o->end - o->base) o = q;
        }
        // Live inner mappings own their pages even when the outer pool dies.
        if (child_end > a) {
            pthread_rwlock_unlock(&g_pool_mu);
            a = child_end < p->hi ? child_end : p->hi;
            continue;
        }
        // Re-evaluate at every ownership boundary, including a more specific
        // enclosing pool which begins before the current parent ends.
        e = next;
        if (o) { if (o->hi < e) e = o->hi; fd = pool_fd(o, &own); off = (off_t)(a - o->lo + o->boff); }
        pthread_rwlock_unlock(&g_pool_mu);
        uint64_t n = e - a; int ok = 0;
        if (fd >= 0) {
            uint8_t *tmp = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off);
            if (tmp != MAP_FAILED) { vk_pool_copy_guest(tmp, mem, n, dm_alias_unmapped); munmap(tmp, n); ok = mmap(mem, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, off) == mem; }
            if (own) close(fd);
            if (!ok) { static int said; if (!said++) VKLOG("[RED] memory pool %p +%#llx inside another pool: its pages could not go back to that pool's buffer (errno %d): anonymous memory, which the outer pool's next remap replaces", (void *)mem, (unsigned long long)n, errno); }
        }
        if (!ok) copy_back(mem, n);
        a = e;
    }
}
// Pools over ZC_CHUNK are made of chunks of at most that size, each a pool entry with an AHardwareBuffer of its own: the Adreno 830's gralloc allocator service
// (vendor.qti.hardware.display.allocator-service, snapalloc) aborts on a BLOB of 812 MB ("ubsan: mul-overflow" in SnapConstraintManager::AlignmentToAlignedConstraints),
// and the whole Android UI restarts with it; 400 MB ones work (13 Sentinels: Aegis Rim's 0x32c00000-byte pool). A range across two chunks has no buffer (vk_pool_of)
#define ZC_CHUNK 0x10000000ull
static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy);
static uint64_t g_zc_bytes, g_cp_bytes, g_lazy_total, g_lazy_bytes, g_used_bytes;   // made zero-copy, copied, made lazy, lazy ones given their buffer, found by vk_pool_of so far (DM_VK_MEMLOG; removed pools are not taken off)
// Lazy pools: a pool's buffer is made only when the GPU first uses it (vk_pool_of, pool_back), through the slabs and kept buffers as at creation; until then its pages stay
// the game's anonymous memory, taken only where it writes and swappable. A hardware buffer's pages are all taken when it is allocated and never swapped: Pokemon Pokopia
// makes 4.96 GB of pools in its first seconds, of which the GPU had used 512 MB by its third frame, and with all of it backed Android's low-memory killer ended the game
// within seconds on an AYN Thor (11.5 GB). The cost moves to the first use: the copy of the pool's contents (up to ZC_CHUNK) on the replay's thread (vk_pool_of: a buffer
// binding, copy, fill or upload; mtl_addr only finds the pool), while the game's writes into each 16 MB slice wait for that slice. Only pools the dirty-page tracker holds
// and whole host pages (nvn_dirty_swap replaces their pages with no write lost: nvnMemoryPoolInitialize registers the range first; a sparse pool's runs are not registered
// and are backed when made).
// DM_VK_ZEROCOPY_LAZY: 0, none; 1, also the chunks of pools over ZC_CHUNK (Pokopia on the Thor; the big pools of Xenoblade Chronicles 3, Tears of the Kingdom and
// 13 Sentinels are not measured with it); 2, every page-aligned pool on any device. Unset: none, or the pools of one chunk where the CPU reads hardware buffers uncached
static int zc_lazy_mode(void) { static int v = -2; if (v == -2) { const char *e = getenv("DM_VK_ZEROCOPY_LAZY"); v = e && *e ? atoi(e) : -1; } return v; }
// Where the CPU reads hardware buffers uncached, the pools of one chunk are lazy (DM_VK_ZEROCOPY_LAZY unset or 1): a pool the GPU never uses (command memory, shader code,
// texture and sampler descriptors, which the replay reads and the GPU does not) keeps the CPU's cached pages, and one it uses is backed the first time. On a Retroid
// Pocket 5 (Adreno 650, Android 13, kernel 4.19) every BLOB hardware buffer, whatever its CPU usage, and every Vulkan memory type, HOST_CACHED included, read at
// 1.7-1.9 GB/s against 16-21 GB/s for malloc (163 ns a scattered line against 43), and wrote at full speed (write-combined); an AYN Thor's read at 35-47 GB/s, as its
// malloc memory. Pokemon Legends: Z-A's replay walked its 36 MB command pool through such pages, 24 ms of a 37 ms frame; with the pool left cached it took 12 ms and
// the game held its 30 fps in handheld mode. The check, at the first pool, reads 1 MB of a new hardware buffer and of malloc memory, best of 3 each
static volatile uint64_t g_read_sink;
static uint64_t read_ns(const uint8_t *p, size_t n) {
    uint64_t best = UINT64_MAX;
    for (int k = 0; k < 3; k++) {
        struct timespec t0, t1; uint64_t s = 0; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (size_t i = 0; i < n / 8; i++) s += ((const uint64_t *)p)[i];
        clock_gettime(CLOCK_MONOTONIC, &t1); g_read_sink += s;
        uint64_t ns = (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec)); if (ns < best) best = ns;
    }
    return best ? best : 1;
}
static int zc_uncached(void) {
    static int v = -1; if (v >= 0) return v;
    enum { N = 1 << 20 }; v = 0;
    AHardwareBuffer_Desc d = {N, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    AHardwareBuffer *ahb = NULL; if (AHardwareBuffer_allocate(&d, &ahb)) return v;
    int sv[2], fds[16], nfd = -1;
    if (!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) { if (!AHardwareBuffer_sendHandleToUnixSocket(ahb, sv[0])) nfd = recv_fds(sv[1], fds, 16); close(sv[0]); close(sv[1]); }
    uint8_t *a = nfd >= 1 ? mmap(NULL, N, PROT_READ | PROT_WRITE, MAP_SHARED, fds[0], 0) : MAP_FAILED, *m = malloc(N);
    for (int i = 0; i < nfd; i++) close(fds[i]);
    if (a != MAP_FAILED && m) {
        memset(a, 1, N); memset(m, 1, N);
        uint64_t ta = read_ns(a, N), tm = read_ns(m, N); v = ta > 4 * tm;
        VKLOG("hardware buffers: the CPU reads one at %.0f MB/s, malloc memory at %.0f MB/s%s", N / (ta / 1e9) / 1e6, N / (tm / 1e9) / 1e6,
              v ? ": uncached, so pools of one chunk stay in cached memory until the GPU first uses them" : "");
    }
    if (a != MAP_FAILED) munmap(a, N);
    free(m); AHardwareBuffer_release(ahb);
    return v;
}
// DM_VK_ZEROCOPY_MAX_MB=<n>: pools bigger than n MB are copied, not zero-copy, and kept whole (a copied pool takes no hardware buffer, so no chunks). The Legion Y700
// 2023's gralloc aborts the process (no error returned) allocating a hardware buffer for Unicorn Overlord's 860 MB pool, while its pools up to 250 MB are fine
static int zc_over(uint64_t size) { static uint64_t m = 1; if (m == 1) { const char *e = getenv("DM_VK_ZEROCOPY_MAX_MB"); m = e && atoi(e) > 0 ? (uint64_t)atoi(e) << 20 : 0; } return m && size > m; }
static int zc_off(void) { static int v = -1; if (v < 0) v = getenv("DM_VK_NO_ZEROCOPY") != NULL; return v; }   // DM_VK_NO_ZEROCOPY (set at all): every pool copied
void mtl_pool_add(const void *mem, uint64_t size) {
    vk_init();
    if (!size) return;
    uint64_t a = (uint64_t)(uintptr_t)mem; int whole = ((a | size) & 0xfff) || zc_over(size);   // copied in one piece
    uint64_t c = whole ? size : ZC_CHUNK; int m = zc_lazy_mode();
    static uint64_t pg; if (!pg) pg = (uint64_t)getpagesize();   // (a 16 KB-page kernel: a pool only 4 KB-aligned is not swapped in place, it is copied as before)
    // (zero copy off: no lazy pools, and no uncached-read check either)
    int lazy = !whole && !zc_off() && !((a | size) & (pg - 1)) && m && (m >= 2 || (size > c ? m == 1 : zc_uncached())) && nvn_dirty_tracked(mem, size);
    for (uint64_t o = 0; o < size; o += c) pool_add_one((const uint8_t *)mem + o, size - o < c ? size - o : c, a, a + size, lazy);
    if (size > c) VKLOG("memory pool %p +%#llx: %llu chunks of at most %#llx", mem, (unsigned long long)size, (unsigned long long)((size + c - 1) / c), c);
}
// The pool line: pools made and dropped with their time on the calling threads and the reuse counts, at most once a second and only for a second in which
// pools took 20 ms or more (loads): "memory pools in the last 1.0 s: 212 made (148.0 MB, 640.0 ms; 150 from kept buffers), 180 dropped (...)"; with lazy pools
// given their buffer that second, also how many, their size and time ("4 given their buffer at first use (96.0 MB, 41.0 ms)")
static uint64_t pool_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static pthread_mutex_t g_pn_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_pn_t0, g_pn_n[3], g_pn_b[3], g_pn_ns[3], g_pn_hit0, g_pn_slab0;
static uint64_t g_pn_finalize_lock_ns, g_pn_finalize_map_ns;
static uint64_t g_pn_classes[3][VK_POOL_OBS_CLASSES];
static void pool_note(int kind, uint64_t bytes, uint64_t ns, uint64_t lock_ns, uint64_t map_ns) {   // kind 0: made, 1: dropped, 2: a lazy pool given its buffer (lock order: g_pn_mu, then g_zcf_mu or g_slab_mu)
    uint64_t now = pool_ns(); char b[640] = "", detail[768] = "";
    pthread_mutex_lock(&g_pn_mu);
    if (!g_pn_t0) g_pn_t0 = now;
    g_pn_n[kind]++; g_pn_b[kind] += bytes; g_pn_ns[kind] += ns;
    ++g_pn_classes[kind][vk_pool_observe_class(bytes)];
    g_pn_finalize_lock_ns += lock_ns;
    g_pn_finalize_map_ns += map_ns;
    if (now - g_pn_t0 >= 1000000000ull) {
        pthread_mutex_lock(&g_zcf_mu);
        uint64_t hit = g_zcf_hit, kn = (uint64_t)g_nzcf, kb = g_zcf_bytes;
        uint64_t budget = atomic_load_explicit(&g_zcf_budget,memory_order_relaxed);
        uint64_t pending_bytes = g_zcf_pending_bytes;
        vk_pool_reuse_observation obs = g_zcf_observation;
        memset(&g_zcf_observation,0,sizeof g_zcf_observation);
        pthread_mutex_unlock(&g_zcf_mu);
        pthread_mutex_lock(&g_slab_mu); uint64_t su = g_slab_used, sbytes = g_slab_bytes; pthread_mutex_unlock(&g_slab_mu);
        if (g_pn_ns[0] + g_pn_ns[1] + g_pn_ns[2] >= 20000000ull) {
            int k = snprintf(b, sizeof b, "memory pools in the last %.1f s: %llu made (%.1f MB, %.1f ms; %llu in slab slots, %llu from kept buffers), %llu dropped (%.1f MB, %.1f ms); slabs %.1f MB, %llu buffers kept (%.1f MB)",
                     (now - g_pn_t0) / 1e9, (unsigned long long)g_pn_n[0], g_pn_b[0] / 1048576.0, g_pn_ns[0] / 1e6, (unsigned long long)(su - g_pn_slab0), (unsigned long long)(hit - g_pn_hit0),
                     (unsigned long long)g_pn_n[1], g_pn_b[1] / 1048576.0, g_pn_ns[1] / 1e6, sbytes / 1048576.0, (unsigned long long)kn, kb / 1048576.0);
            if (g_pn_n[2] && k > 0 && (size_t)k < sizeof b)
                snprintf(b + k, sizeof b - (size_t)k, "; %llu given their buffer at first use (%.1f MB, %.1f ms)", (unsigned long long)g_pn_n[2], g_pn_b[2] / 1048576.0, g_pn_ns[2] / 1e6);
            // Report logical chunk classes and allocation-size cache charges
            // only with the existing busy-window log; never log per allocation.
            int n = snprintf(detail,sizeof detail,
                "POOL_REUSE_WINDOW budget_bytes=%llu hit=%llu empty=%llu size_miss=%llu fence_blocked=%llu admitted=%llu budget_zero=%llu entry_limit=%llu capacity=%llu evicted=%llu pending_allocation_bytes=%llu retained_allocation_bytes=%llu slab_allocation_bytes=%llu ordinary_retirement_allocation_bytes=%llu",
                (unsigned long long)budget,(unsigned long long)obs.hit,(unsigned long long)obs.empty,
                (unsigned long long)obs.size_miss,(unsigned long long)obs.fence_blocked,
                (unsigned long long)obs.admitted,(unsigned long long)obs.budget_zero,
                (unsigned long long)obs.entry_limit,(unsigned long long)obs.capacity,(unsigned long long)obs.evicted,(unsigned long long)pending_bytes,(unsigned long long)kb,(unsigned long long)sbytes,
                (unsigned long long)atomic_load_explicit(&g_pool_retiring_bytes, memory_order_relaxed));
            for (unsigned i=0;i<3 && n>0 && (size_t)n<sizeof detail;i++)
                n += snprintf(detail+n,sizeof detail-(size_t)n," %s=%llu,%llu,%llu,%llu,%llu",
                    i==0?"created":i==1?"destroyed":"lazy_backed",
                    (unsigned long long)g_pn_classes[i][0],(unsigned long long)g_pn_classes[i][1],
                    (unsigned long long)g_pn_classes[i][2],(unsigned long long)g_pn_classes[i][3],
                    (unsigned long long)g_pn_classes[i][4]);
            if (g_pn_finalize_lock_ns || g_pn_finalize_map_ns) {
                size_t offset = strlen(b);
                snprintf(b + offset, sizeof b - offset, "; finalize table+lock %.1f ms, guest mapping %.1f ms",
                         g_pn_finalize_lock_ns / 1e6, g_pn_finalize_map_ns / 1e6);
            }
        }
        g_pn_finalize_lock_ns = g_pn_finalize_map_ns = 0;
        memset(g_pn_classes,0,sizeof g_pn_classes);
        g_pn_t0 = now; g_pn_hit0 = hit; g_pn_slab0 = su; memset(g_pn_n, 0, sizeof g_pn_n); memset(g_pn_b, 0, sizeof g_pn_b); memset(g_pn_ns, 0, sizeof g_pn_ns);
    }
    pthread_mutex_unlock(&g_pn_mu);
    if (*b) vk_diag_async_put(&g_vk_diag_async,b);
    if (*detail) vk_diag_async_put(&g_vk_diag_async,detail);
}
// The pool's buffer is made before the write lock is taken, and the entry only put in under it: the hardware buffer (a binder call to the allocator service), the copy
// into it and the driver's import take milliseconds each, and every lookup waits on the lock (vk_pool_of: each buffer binding of each draw on the replay thread, and the
// game threads' mtl_addr, once a pool was added or removed). Pokémon Scarlet makes and drops pools on three threads at once while a thrown ball flies (its capture assets,
// ~180 MB read in 1.5 s): the replay thread stood almost still for a second with the GPU idle (simpleperf), in frames of 100-580 ms
static pthread_mutex_t g_lazy_mu = PTHREAD_MUTEX_INITIALIZER;   // one pool backed at a time (pool_back); mtl_pool_del takes it first, so no entry moves while one is backed
static int pair_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
// Caller holds the pool table read lock. Only live zero-copy children own
// mappings which the outer placement must exclude. Sort/merge after unlock.
static int pool_collect_inner_locked(const vkpool_t *p,uint64_t **out,int *count) {
    uint64_t *r=NULL;int n=0,cap=0;
    *out=NULL;*count=0;
    for(int j=pool_overlap_next(0,p->lo,p->hi);j<g_npool;j=pool_overlap_next(j+1,p->lo,p->hi))if(pool_within(&g_pool[j],p)) {
        if(n==cap) {
            cap=cap?2*cap:8;
            uint64_t *next=realloc(r,(size_t)cap*2*sizeof *r);
            if(!next){free(r);return -1;}
            r=next;
        }
        r[2*n]=g_pool[j].lo>p->lo?g_pool[j].lo:p->lo;
        r[2*n+1]=g_pool[j].hi<p->hi?g_pool[j].hi:p->hi;
        ++n;
    }
    *out=r;*count=n;return 0;
}
static int pool_merge_inner_ranges(uint64_t *r,int n) {
    if(n<2)return n;
    qsort(r,(size_t)n,2*sizeof *r,pair_cmp);
    int k=0;
    for(int i=1;i<n;i++) {
        if(r[2*i]<=r[2*k+1]) {if(r[2*i+1]>r[2*k+1])r[2*k+1]=r[2*i+1];}
        else {++k;r[2*k]=r[2*i];r[2*k+1]=r[2*i+1];}
    }
    return k+1;
}
static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy) {
    uint64_t t0 = pool_ns();
    vkpool_t q, *p = &q; memset(p, 0, sizeof *p);
    p->lo = (uint64_t)(uintptr_t)mem; p->hi = p->lo + size; p->base = base; p->end = end;
    // A pool over memory that another pool covers is never lazy: it is made now, as "Pools inside pools" says (lazy, its buffer would come when the GPU first used it, and
    // a pool made inside it in between, or the one around it, would then lose or take pages). One that overlaps a lazy pool still without its buffer is made under
    // g_lazy_mu, so not while pool_back maps that pool around the pools inside it (lock order: g_lazy_mu, g_nest_mu, g_pool_mu)
    int near = 0;   // 1: it overlaps another pool; 3: one of them is lazy, with no buffer yet
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int j = pool_overlap_next(0, p->lo, p->hi); j < g_npool; j = pool_overlap_next(j+1, p->lo, p->hi)) if (g_pool[j].base != base) {
        near |= __atomic_load_n(&g_pool[j].lazy, __ATOMIC_ACQUIRE) == 1 ? 3 : 1;
        if (g_pool[j].end - g_pool[j].base > end - base) __atomic_store_n(&g_pool[j].has_inner, 1, __ATOMIC_RELEASE);   // nested guest pool: cached outer ranges are stale
        else if (g_pool[j].end - g_pool[j].base < end - base) p->has_inner = 1;   // outer created after its inner pool
    }
    pthread_rwlock_unlock(&g_pool_mu);
    if (near && lazy) { lazy = 0; static int said; if (said++ < 8) VKLOG("memory pool %p +%#llx overlaps another pool: zero-copy now, not lazy", mem, (unsigned long long)size); }
    if (near & 2) pthread_mutex_lock(&g_lazy_mu);
    int inner = 0;   // inside another pool: made as one step against that pool's remap (see "Pools inside pools")
    pthread_mutex_lock(&g_nest_mu);
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int j = pool_overlap_next(0, p->lo, p->hi); j < g_npool; j = pool_overlap_next(j+1, p->lo, p->hi))
        if (g_pool[j].zero_copy && g_pool[j].base != base) { inner = 1; break; }
    uint64_t *inr=NULL;int inn=0;
    int collect_rc=inner && p->has_inner ? pool_collect_inner_locked(p,&inr,&inn) : 0;
    pthread_rwlock_unlock(&g_pool_mu);
    if (!inner) pthread_mutex_unlock(&g_nest_mu);
    zcin_t in={inr,pool_merge_inner_ranges(inr,inn)};
    // A failed exclusion-list allocation cannot authorize remapping children.
    // Use the existing copied-pool fallback without changing guest mappings.
    int zc = ((uintptr_t)mem & 0xfff) || (size & 0xfff) ? -3 : zc_off() ? -4 : zc_over(end - base) ? -5 : lazy ? (p->lazy = 1, 0) : collect_rc ? -7 : pool_zero_copy(p, (uint8_t *)mem, size, 0, &in);
    free(inr);
    if (zc) {
        static int said; if (!said++) VKLOG("[RED] memory pool %p +%#llx could not be zero-copy (%d): a GPU copy is refreshed before each submission (slow)", mem, (unsigned long long)size, zc);
        const char *e = getenv("DM_VK_POOL_CACHED"); int cached = e && atoi(e);
        VkResult r = VK_ERROR_FEATURE_NOT_PRESENT;
        if (cached && vkFlushMappedMemoryRanges && vkInvalidateMappedMemoryRanges) r = pool_copied_alloc(p, size, 1);
        if (r == VK_ERROR_DEVICE_LOST) VKCHK(r);
        if (r) {
            if (cached && mem_diag_on()) VKLOG("[memdiag] cached pool unavailable (%d), using coherent memory", r);
            VKCHK(pool_copied_alloc(p, size, 0));
        }
    }
    pthread_rwlock_wrlock(&g_pool_mu);
    if (g_npool == MAXPOOL) { pthread_rwlock_unlock(&g_pool_mu); die("[vk] too many memory pools"); }
    { static uint64_t ser; p->serial = ++ser; }
    g_pool[g_npool] = q; pool_ord_insert(g_npool++); pool_span_append(g_npool-1); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
    if (q.shadow) pool_shadow_add(g_npool - 1);
    int np = g_npool;
    pthread_rwlock_unlock(&g_pool_mu);
    if (inner) pthread_mutex_unlock(&g_nest_mu);
    if (near & 2) pthread_mutex_unlock(&g_lazy_mu);
    if (np >= 1024 && !(np & (np - 1))) VKLOG("%d memory pools live", np);
    __atomic_fetch_add(zc ? &g_cp_bytes : lazy ? &g_lazy_total : &g_zc_bytes, size, __ATOMIC_RELAXED);
    static int nlog; if (nlog++ < 24) VKLOG("memory pool %p +%#llx: %s (zero-copy %.1f MB, lazy %.1f MB, copied %.1f MB)", mem, (unsigned long long)size, zc ? "copied" : lazy ? "zero-copy when the GPU first uses it" : "zero-copy",
                                        g_zc_bytes / 1048576.0, g_lazy_total / 1048576.0, g_cp_bytes / 1048576.0);
    pool_note(0, size, pool_ns() - t0, 0, 0);
}
// A lazy pool given its buffer, the first time vk_pool_of finds it. serial: the pool's, read with the entry under the read lock. The buffer is made with g_lazy_mu held and the
// entry's own lock free (lookups go on), and put in under the write lock, as pool_add_one does. A failed try is made again a second later, up to LAZY_TRIES in all (an
// allocation refused under memory pressure may pass later); meanwhile, and after the last, the pool has no buffer, and the draws that use it are drawn with a zero buffer
// or skipped ([RED] lines). A pool the host wrote into in the last second (nvn_dirty_swap's 2: a file read may still be writing into it) is tried again a second later
// without counting as a failed try. → 0: backed; 1: the entry holds another pool now (look again); -1: no buffer
enum { LAZY_TRIES = 8 };
static int pool_back(vkpool_t *p, uint64_t serial) {
    uint64_t t0 = pool_ns(), lo = 0, size = 0; int rc, said = 0, gave_up = 0;
    pthread_mutex_lock(&g_lazy_mu);
    // still that pool: a removed last entry keeps its old contents (serial included) and pool_add_one may fill it, so the index is checked too, under the read lock;
    // with g_lazy_mu held no entry is removed or moved, and new ones go after it
    pthread_rwlock_rdlock(&g_pool_mu);
    int st = p - g_pool < g_npool && p->serial == serial ? __atomic_load_n(&p->lazy, __ATOMIC_ACQUIRE) : -1;
    if (st == 1 && t0 < p->lazy_at) st = 2;   // waiting to try again
    lo = p->lo; size = p->hi - p->lo;
    // the pools inside it keep their own pages, as in vk_pool_remap_ro (see "Pools inside pools"): none of them is lazy (pool_add_one), and with g_lazy_mu held none is made
    // or dropped over this pool meanwhile. Kirby and the Forgotten Land makes small pools over files loaded into its 1.4 GB heap pool (#192, #239)
    uint64_t *inr = NULL; int inn = 0;
    if (st == 1 && pool_collect_inner_locked(p,&inr,&inn)) st=2;
    pthread_rwlock_unlock(&g_pool_mu);
    inn=pool_merge_inner_ranges(inr,inn);
    if (st == 1) {
        vkpool_t q; memset(&q, 0, sizeof q); zcin_t in = {inr, inn};
        rc = pool_zero_copy(&q, (uint8_t *)(uintptr_t)lo, size, 1, &in);
        if (inn && !rc) { static int n; if (n++ < 8) VKLOG("memory pool %#llx +%#llx: given its buffer around the %d pools inside it", (unsigned long long)lo, (unsigned long long)size, inn); }
        pthread_rwlock_wrlock(&g_pool_mu);
        if (!rc) {   // (the whole pool on the new buffer: pages an earlier try left on a dropped one included)
            p->buf = q.buf; p->mem = q.mem; p->ahb = q.ahb; p->boff = q.boff; p->slab = q.slab; p->slot = q.slot; p->allocation_bytes = q.allocation_bytes; p->zero_copy = 1; p->left = 0; __atomic_store_n(&p->lazy, 0, __ATOMIC_RELEASE);
            __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);   // a descriptor set memo built with vk_zero_buffer() for it is not reused (set_memo_get keys on vk_pool_gen)
        } else {
            if (q.left > p->left) p->left = q.left;   // from mem, so the longest covers the others
            if (rc == 2) p->lazy_at = pool_ns() + 1000000000ull;   // written by the host lately: later, and not a failed try
            else { gave_up = rc == 1 || ++p->lazy_n >= LAZY_TRIES; p->lazy_at = pool_ns() + 1000000000ull; if (gave_up) __atomic_store_n(&p->lazy, 2, __ATOMIC_RELEASE); }   // (1: the tracker will not hold it later either)
        }
        uint32_t tries = p->lazy_n;
        pthread_rwlock_unlock(&g_pool_mu);
        if (rc == 2) { static uint64_t n; uint64_t k = ++n; if (k <= 8 || !(k & (k - 1))) VKLOG("memory pool %#llx +%#llx: the host wrote into it in the last second, so its buffer is made a second later (drawn with a zero buffer or skipped meanwhile; %llu so far)",
                                                                                      (unsigned long long)lo, (unsigned long long)size, (unsigned long long)k); rc = -1; }
        else if (rc) { static int n; if (n++ < 8 || gave_up) said = rc; rc = -1; if (said) VKLOG("[RED] memory pool %#llx +%#llx: no buffer when the GPU first used it (%d%s), try %u; %s", (unsigned long long)lo,
                  (unsigned long long)size, said, said == 1 ? ": the dirty-page tracker does not hold its pages" : "", tries ? tries : 1, gave_up ? "no more tries: draws that use it are drawn with a zero buffer or skipped" :
                  "tried again in a second, its draws drawn with a zero buffer or skipped meanwhile"); }
        else __atomic_fetch_add(&g_lazy_bytes, size, __ATOMIC_RELAXED);
    } else rc = st < 0 ? 1 : st ? -1 : 0;   // removed, waiting or failed, or backed by another thread meanwhile
    pthread_mutex_unlock(&g_lazy_mu);
    free(inr);
    if (st == 1 && !rc) {
        uint64_t ns = pool_ns() - t0; pool_note(2, size, ns, 0, 0);
        static int nlog; if (ns >= 16000000ull && nlog++ < 32) VKLOG("memory pool %#llx +%#llx: its buffer took %.1f ms when the GPU first used it", (unsigned long long)lo, (unsigned long long)size, ns / 1e6);
    }
    return rc;
}
// Plan only on a local snapshot after removing the original entry. A failed
// lazy placement can leave a prefix mapped even without an imported buffer.
// Use that same ownership-aware restoration path, not an unconditional remap.
static void pool_baseline_release(vkpool_t *p);
static int pool_restore_plan_locked(vkpool_t *p,int *nested,int *inlazy) {
    *nested=*inlazy=0;
    if (!p->zero_copy) {
        if (!p->left) return 0;
        p->hi = p->lo + p->left;
    }
    // Only overlapping live chunks can own any part of the restore span.
    for (int j=pool_overlap_next(0,p->lo,p->hi);j<g_npool;j=pool_overlap_next(j+1,p->lo,p->hi)) {
        int parent=pool_range_within(p,&g_pool[j]);
        *nested|=parent||pool_within(&g_pool[j],p);
        *inlazy|=parent&&__atomic_load_n(&g_pool[j].lazy,__ATOMIC_ACQUIRE)==1;
    }
    return 1;
}
static void pool_restore_pages(vkpool_t *p,int nested) {
    if(nested)pool_copy_back(p);
    else copy_back((uint8_t *)(uintptr_t)p->lo,p->hi-p->lo);
}
void mtl_pool_del(const void *mem) {
    int trace = dm_crash_trace_armed();
    for (;;) {   // every chunk of the pool
        uint64_t start = trace ? pool_ns() : 0;
        pthread_mutex_lock(&g_lazy_mu); pthread_mutex_lock(&g_nest_mu); pthread_rwlock_wrlock(&g_pool_mu);   // (lock order: g_lazy_mu, g_nest_mu, g_pool_mu)
        int i = 0; while (i < g_npool && g_pool[i].base != (uint64_t)(uintptr_t)mem) i++;
        if (i == g_npool) { pthread_rwlock_unlock(&g_pool_mu); pthread_mutex_unlock(&g_nest_mu); pthread_mutex_unlock(&g_lazy_mu); return; }
        vkpool_t p = g_pool[i]; pool_ord_remove(i); g_pool[i] = g_pool[--g_npool]; pool_span_removed(i); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
        if (p.shadow) pool_shadow_remove(i);
        if (i != g_npool && g_pool[i].shadow) {
            pool_shadow_remove(g_npool);
            pool_shadow_add(i);
        }
        vkpool_t span = p;
        int nested, inlazy;
        int restore = pool_restore_plan_locked(&span,&nested,&inlazy);
        pthread_rwlock_unlock(&g_pool_mu); if (!inlazy) pthread_mutex_unlock(&g_lazy_mu);
        if (!nested) pthread_mutex_unlock(&g_nest_mu);
        uint64_t t0 = pool_ns();
        // Replay serialization prevents pool insertion/removal during this
        // operation. For a non-nested chunk there is no second table scan.
        if (restore) pool_restore_pages(&span,nested);
        uint64_t mapped = trace ? pool_ns() - t0 : 0;
        if (nested) pthread_mutex_unlock(&g_nest_mu);
        if (inlazy) pthread_mutex_unlock(&g_lazy_mu);
        pool_baseline_release(&p);
        { void vk_tbuf_drop_pool(uint64_t); vk_tbuf_drop_pool(p.serial); }   // the texel buffer views over its buffer (gfx_vk_tex.c), before the buffer itself goes or is kept
        if (p.slab) slab_give(p.slab, p.slot, pool_retire_fence());   // the slot goes back to its slab (the GPU may still read it until that submission is done)
        else if (p.buf && !(p.zero_copy && p.ahb && zcf_put(p.ahb, p.buf, p.mem, p.hi - p.lo, p.allocation_bytes))) {   // (kept for the next pool of its size; a lazy pool may have no buffer)
            pool_defer_free_buffer(p.buf, p.mem, p.allocation_bytes);
            if (p.ahb) AHardwareBuffer_release(p.ahb);
        }
        pool_note(1, p.hi - p.lo, pool_ns() - t0, trace ? t0 - start : 0, mapped);
    }
}
extern int g_pool_slots;   // gfx_vk_exec.c: DM_VK_POOL_SLOTS (live)
// back: a lazy pool is given its buffer (vk_pool_of); 0: it is only found (mtl_addr: the CPU's address of shader code at SetShaders, which the GPU may never read)
static vkpool_t *pool_lookup_locked(uint64_t addr, uint64_t len, int *across) {
    vkpool_t *r = NULL;
    int lo = 0, hi = g_npool;   // the last pool by lo that starts at or below addr
    while (lo < hi) { int m = (lo + hi) / 2; if (g_pool[g_pool_ord[m]].lo <= addr) lo = m + 1; else hi = m; }
    if (lo > 0) { vkpool_t *p = &g_pool[g_pool_ord[lo - 1]]; if (addr + len <= p->hi) r = p; }
    if (r && !__atomic_load_n(&r->has_inner, __ATOMIC_ACQUIRE)) return r;
    // Cache only exact slow-path ranges, under the pool read lock. A
    // mutation or lazy backing bumps the generation before releasing the
    // write lock, invalidating both hits and misses (including moved slots).
    enum { LOOKUP_CACHE_SIZE = 256 };
    static __thread struct {
        uint64_t addr, len;
        uint32_t generation;
        int valid, across;
        vkpool_t *result;
    } memo[LOOKUP_CACHE_SIZE];
    uint32_t generation = __atomic_load_n(&g_pool_gen, __ATOMIC_ACQUIRE);
    unsigned key = (unsigned)(((addr ^ (addr >> 12) ^ (len * 0x9E3779B97F4A7C15ull)) * 0x9E3779B97F4A7C15ull) >> 56);
    if (memo[key].valid && memo[key].generation == generation &&
        memo[key].addr == addr && memo[key].len == len) {
        *across |= memo[key].across;
        return memo[key].result;
    }
    int found_across = 0;
    // The most recent start is not necessarily the smallest logical pool.
    // Keep the binary-search fast path for an unambiguous candidate.
    // Only overlapping chunks can contain a nonempty range or report a
    // cross-chunk miss. Keep dense order and the existing zero-length semantics.
    for (int i = len ? pool_overlap_next(0, addr, addr + len) : 0; i < g_npool;
         i = len ? pool_overlap_next(i + 1, addr, addr + len) : i + 1) {
        vkpool_t *p = &g_pool[i];
        if (addr >= p->lo && addr + len <= p->hi) {
            if (!r || p->end-p->base < r->end-r->base) r = p;
        } else if (addr >= p->lo && addr < p->hi && addr + len <= p->end) found_across = 1;
    }
    memo[key].addr = addr; memo[key].len = len; memo[key].generation = generation;
    memo[key].valid = 1; memo[key].across = found_across; memo[key].result = r;
    *across |= found_across;
    return r;
}
static vkpool_t *pool_find(uint64_t addr, uint64_t len) {
    // Reject overflow before either the unlocked cache or the locked lookup.
    if (len > UINT64_MAX - addr) return NULL;
    // the pools this thread found, while none was added or removed: the replay looks up every buffer binding of every draw, and the read lock alone was ~6% of it.
    // One slot per hash of the address's 4 KB page (a hit is checked against the pool's range, so a slot shared by two pages only costs a miss). The last four
    // pools found, tried in turn, were too few for Breath of the Wild: it keeps over 4,096 pools live and a frame's draws bind buffers in hundreds of them, so
    // most lookups took the lock and the search: 13% of a Galaxy S25 Ultra's replay thread (DM_VK_PROF: 9% in the lock calls, 4% in the function) and 4% with
    // these slots; the replay of 4,850 draws in its woods went from 11.3 to 8.1 ms a frame, and that spot from 30 fps to 60. Pages of different pools that hash to
    // one slot evict each other, so a slot miss tries the last four pools found, as before the slots, before it takes the lock: a game with a few hot pools and
    // more than 512 pages bound a frame loses nothing to them. DM_VK_POOL_SLOTS=0 (live): the last four alone, for A/B runs against `replay per frame`.
    // GPU cache entries have backing. Giving a lazy pool its buffer bumps g_pool_gen.
    // A pool with any smaller nested pool cannot be returned from these caches: its range covers bytes owned by the nested buffer. Force a locked lookup instead.
    enum { PC = 512 }; static __thread struct { uint32_t gen; vkpool_t *p[PC], *last[4]; } c;   // gen: g_pool_gen + 1 (0: empty)
    uint32_t g = __atomic_load_n(&g_pool_gen, __ATOMIC_ACQUIRE) + 1; unsigned ck = (unsigned)(((addr >> 12) * 0x9E3779B97F4A7C15ull) >> 55);   // (9 bits)
    if (c.gen == g) {
        if (g_pool_slots) { vkpool_t *p = c.p[ck]; if (p && addr >= p->lo && addr + len <= p->hi && !__atomic_load_n(&p->has_inner, __ATOMIC_ACQUIRE)) return p; }
        for (int i = 0; i < 4; i++) { vkpool_t *p = c.last[i]; if (p && addr >= p->lo && addr + len <= p->hi && !__atomic_load_n(&p->has_inner, __ATOMIC_ACQUIRE)) { c.p[ck] = p; return p; } }
    }
    vkpool_t *r; int across, lazy; uint64_t serial;
again:   // (pool_back found another pool in the entry: the one looked up was removed meanwhile)
    r = NULL; across = 0; lazy = 0; serial = 0;
    pthread_rwlock_rdlock(&g_pool_mu);
    r = pool_lookup_locked(addr, len, &across);
    if (r) { serial = r->serial; lazy = __atomic_load_n(&r->lazy, __ATOMIC_ACQUIRE); if (lazy == 1 && r->lazy_at && pool_ns() < r->lazy_at) lazy = 2; }
    pthread_rwlock_unlock(&g_pool_mu);
    if (lazy == 2) r = NULL;   // its buffer could not be made (pool_back said why), for now or for good
    else if (lazy) { int b = pool_back(r, serial); if (b > 0) goto again; if (b) r = NULL; }
    if (r && !__atomic_load_n(&r->used, __ATOMIC_RELAXED) && !__atomic_exchange_n(&r->used, 1, __ATOMIC_RELAXED)) __atomic_fetch_add(&g_used_bytes, r->hi - r->lo, __ATOMIC_RELAXED);
    if (r) { if (c.gen != g) { memset(&c, 0, sizeof c); c.gen = g; } c.p[ck] = r; memmove(&c.last[1], &c.last[0], 3 * sizeof *c.last); c.last[0] = r; }
    if (!r && across) { static uint64_t n; uint64_t k = ++n; if (!(k & (k - 1))) LOG("[RED] [vk] %llu ranges across two chunks of a memory pool (ZC_CHUNK; this one %#llx +%#llx): no buffer for them", (unsigned long long)k, (unsigned long long)addr, (unsigned long long)len); }
    return r;
}
vkpool_t *vk_pool_of(uint64_t addr, uint64_t len) { return pool_find(addr, len); }
uint32_t vk_pool_gen(void) { return __atomic_load_n(&g_pool_gen, __ATOMIC_ACQUIRE); }   // pools added or removed (gfx_vk_exec.c's descriptor set memo: vk_pool_of's results hold while it is unchanged)
int vk_buf_at(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    vkpool_t *p = vk_pool_of(addr, len ? len : 1);
    if (!p) return 0;
    *buf = p->buf; *off = addr - p->lo + p->boff; return 1;
}
int mtl_addr(uint64_t addr, uint64_t len, void **buf, uint64_t *off) {
    if (!len) len = 1;
    if (len > UINT64_MAX - addr) return 0;
    // Guest shader setup may translate an address outside replay's
    // submission lock. Snapshot the range while its slot is stable.
    pthread_rwlock_rdlock(&g_pool_mu);
    int across = 0;
    const vkpool_t *pool = pool_lookup_locked(addr, len, &across);
    int found = pool != NULL;
    uint64_t base = found ? pool->lo : 0;
    pthread_rwlock_unlock(&g_pool_mu);
    if (!found) return 0;
    if (buf) *buf = (void *)(uintptr_t)base;
    if (off) *off = addr - base;
    return 1;
}
void mtl_alias_drop_pool(const void *pool) { void vk_tex_drop_pool(const void *); vk_tex_drop_pool(pool); }
// The NVN flags of the pool at mem (hle_nvn.c, after mtl_pool_add): a copied pool the CPU maps uncached (CPU_UNCACHED, 0x2) is one the game writes and the GPU reads;
// the game reads GPU results from cached memory, so such a pool is not copied back after each submission
void vk_pool_set_flags(const void *mem, int flags) {
    // Writes to pool flags must exclude concurrent readers (vk_pools_sync,
    // guest buffer and texture lookups). A read lock did not do so.
    pthread_rwlock_wrlock(&g_pool_mu);
    for (int i = 0; i < g_npool; i++) if (g_pool[i].base == (uint64_t)(uintptr_t)mem) g_pool[i].flags = flags;   // (every chunk of it)
    pthread_rwlock_unlock(&g_pool_mu);
}
static _Atomic uint64_t g_pool_baseline_failures;
uint64_t vk_pool_baseline_failures(void) {
    return atomic_load_explicit(&g_pool_baseline_failures, memory_order_relaxed);
}
// Keep the ordinary contiguous path. After pressure relief a large pool
// may fit as independent allocations even if the address space is fragmented.
enum { POOL_BASELINE_PART = 1u << 20 };
static inline uint8_t *pool_baseline_span(vkpool_t *p,uint64_t off,size_t *n) {
    if (p->baseline) return p->baseline+off;
    size_t within=off%POOL_BASELINE_PART;
    if (*n>POOL_BASELINE_PART-within) *n=POOL_BASELINE_PART-within;
    return p->baseline_parts[off/POOL_BASELINE_PART]+within;
}
static void pool_baseline_release(vkpool_t *p) {
    if (p->baseline_parts) {
        uint64_t count=1+(p->hi-p->lo-1)/POOL_BASELINE_PART;
        for (uint64_t i=0;i<count;++i) free(p->baseline_parts[i]);
        free(p->baseline_parts);
        p->baseline_parts=NULL;
    }
    free(p->baseline);
    p->baseline=NULL;
}
static uint8_t **pool_baseline_split(uint64_t size) {
    uint64_t count=1+(size-1)/POOL_BASELINE_PART;
    if (count>SIZE_MAX/sizeof(uint8_t *)) return NULL;
    uint8_t **parts=malloc(count*sizeof *parts);
    if (!parts) return NULL;
    for (uint64_t i=0;i<count;++i) {
        size_t n=size<POOL_BASELINE_PART?size:POOL_BASELINE_PART;
        parts[i]=malloc(n);
        if (!parts[i]) {
            while (i) free(parts[--i]);
            free(parts);
            return NULL;
        }
        size-=n;
    }
    return parts;
}
static void pool_baseline_prepare(vkpool_t *p, uint64_t size) {
    if (p->baseline || p->baseline_parts) return;
    p->baseline = malloc(size);
    if (!p->baseline && size>POOL_BASELINE_PART &&
        __atomic_load_n(&p->baseline_disabled,__ATOMIC_ACQUIRE))
        p->baseline_parts=pool_baseline_split(size);
    if (!p->baseline && !p->baseline_parts) {
        __atomic_store_n(&p->baseline_disabled, 1, __ATOMIC_RELEASE);
        atomic_fetch_add_explicit(&g_pool_baseline_failures, 1, memory_order_relaxed);
        VKRED_ONCE(198, "copied-pool baseline allocation failed (%llu bytes); withholding submission",
                   (unsigned long long)size);
        return;
    }
    __atomic_store_n(&p->baseline_disabled, 0, __ATOMIC_RELEASE);
    p->synced = 0;
    if (mem_diag_on()) VKLOG("[memdiag] copy-back baseline allocated: %.2f MiB", size / 1048576.0);
}

static int pool_cpu_view_racy(uint64_t a, uint64_t n) {
    if (!n || n > UINT64_MAX - a || !vk_pool_baseline_failures()) return 0;
    int racy = 0;
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = pool_overlap_next(0, a, a + n); i < g_npool;
         i = pool_overlap_next(i + 1, a, a + n)) {
        if (__atomic_load_n(&g_pool[i].baseline_disabled, __ATOMIC_ACQUIRE)) {
            racy = 1;
            break;
        }
    }
    pthread_rwlock_unlock(&g_pool_mu);
    return racy;
}

static _Atomic uint64_t g_sync_bytes, g_baseline_upload_bytes;
static uint64_t g_sync_full;
void vk_pool_sync_stats(uint64_t *synced, uint64_t *baseline) {
    *synced = atomic_load_explicit(&g_sync_bytes, memory_order_relaxed);
    *baseline = atomic_load_explicit(&g_baseline_upload_bytes, memory_order_relaxed);
}
// Copied pools: the guest's bytes into the GPU copy. The first sync copies the whole pool; later ones copy only the 64 KB blocks with pages the CPU wrote since the last
// sync (nvn_dirty's write-protect tracking: a block is protected again before it is copied, so a write during the copy is caught by the next sync). An 860 MB
// pool copied whole at every submission (Unicorn Overlord on a Legion Y700 2023) ran at a few frames a second
// Dirty blocks arrive in ascending order. Keep a bounded union of cache
// atoms; if it fragments beyond capacity, use the original rounded hull.
typedef struct {
    struct { uint64_t lo,hi; } spans[64];
    unsigned n;
    int hull;
} pool_flush_batch;
static void pool_flush_add(pool_flush_batch *b,const vkpool_t *p,uint64_t lo,uint64_t hi) {
    if (!p->noncoherent || lo>=hi) return;
    uint64_t size=p->hi-p->lo, atom=V.props.limits.nonCoherentAtomSize;
    lo-=lo%atom;
    uint64_t pad=(atom-hi%atom)%atom;
    hi=pad>=size-hi?size:hi+pad;
    if (b->n && (b->hull || lo<=b->spans[b->n-1].hi)) {
        if (hi>b->spans[b->n-1].hi) b->spans[b->n-1].hi=hi;
        return;
    }
    if (b->n==sizeof b->spans/sizeof *b->spans) {
        b->n=1; b->hull=1; b->spans[0].hi=hi;
        return;
    }
    b->spans[b->n].lo=lo; b->spans[b->n++].hi=hi;
}
static void pool_flush_finish(const pool_flush_batch *b,const vkpool_t *p) {
    if (!b->n) return;
    uint64_t size=p->hi-p->lo,bytes=0;
    VkMappedMemoryRange ranges[sizeof b->spans/sizeof *b->spans];
    for (unsigned i=0;i<b->n;i++) {
        uint64_t lo=b->spans[i].lo,hi=b->spans[i].hi;
        ranges[i]=(VkMappedMemoryRange){VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,NULL,p->mem,
            lo,hi==size?VK_WHOLE_SIZE:hi-lo};
        bytes+=hi-lo;
    }
    int diag=mem_diag_on(); uint64_t t=diag?mem_diag_ns():0;
    VKCHK(vkFlushMappedMemoryRanges(V.dev,b->n,ranges));
    if (diag) mem_diag_note(3,t,bytes);
}

static int vk_pools_sync_(VkCommandBuffer cb);
int vk_pools_sync(VkCommandBuffer cb) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0, bytes = diag ? g_sync_bytes : 0;
    int ok = vk_pools_sync_(cb);
    if (!ok) {
        // Retry outside the registry lock. Only retired, idle slabs qualify.
        slab_pressure_trim(1);
        ok = vk_pools_sync_(cb);
    }
    if (diag) mem_diag_note(1, t, g_sync_bytes - bytes);
    if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[2] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } return ok; }
static int vk_pools_sync_(VkCommandBuffer cb) {
    (void)cb;
    int diag = mem_diag_on(); uint64_t ns[4] = {0}, amount[4] = {0};
    uint64_t reason_count[4] = {0}, reason_bytes[4] = {0};
    uint64_t baseline_bytes = 0, sync_bytes = 0;
#define SYNC_MEASURE(k, n, op) do { if (diag) { uint64_t t_ = mem_diag_ns(); op; ns[k] += mem_diag_ns() - t_; amount[k] += (n); } else { op; } } while (0)
    enum { BLK = 64 << 10 };
    const char *scan = getenv("DM_VK_POOL_DIRTY_SCAN");
    int indexed = !scan || atoi(scan) != 0;
    pthread_rwlock_rdlock(&g_pool_mu);
    unsigned count = indexed ? g_nshadow_pool : (unsigned)g_npool;
    for (unsigned i = 0; i < count; ++i) {
        vkpool_t *p = &g_pool[indexed ? g_pool_shadow[i] : i];
        if (!p->shadow) continue;
        uint8_t *lo = (uint8_t *)(uintptr_t)p->lo; uint64_t size = p->hi - p->lo, st = nvn_dirty_now();
        pool_baseline_prepare(p, size);
        if (!p->baseline && !p->baseline_parts) {
            pthread_rwlock_unlock(&g_pool_mu);
            return 0;
        }
        if (!p->span && (p->span = nvn_dirty_span(lo, size))) p->synced = 0;   // tracked only now: copied whole once more, protected
        if (!p->synced || !p->span) {   // untracked: every sync copies all of it, as before
            if (diag) { int reason = !p->synced ? 0 : 1; reason_count[reason]++; reason_bytes[reason] += size; }
            if (p->span) SYNC_MEASURE(1, size, nvn_dirty_protect(lo, size));
            // Snapshot CPU bytes once. Upload from that exact snapshot
            // while hot instead of reading back a write-combined mapping.
            for (uint64_t off=0;off<size;) {
                size_t n=size-off<BLK?size-off:BLK;
                uint8_t *base=pool_baseline_span(p,off,&n);
                SYNC_MEASURE(3,n,memcpy(base,lo+off,n));
                SYNC_MEASURE(2,n,memcpy(p->shadow+off,base,n));
                off+=n;
            }
            baseline_bytes+=size;
            pool_cache_sync(p, 0, 0, size);
            sync_bytes+=size;g_sync_full++;p->synced=1;p->baseline_complete=0;
            p->stamp0=p->stamp=st;
            continue;
        }
        // judged against the sync before the last: a write whose fault took its generation before the last sync's stamp but stored it after that sync looked
        // at its block would otherwise never count (its page is writable from then on, and clean by every later stamp). A dirty block is copied twice
        pool_flush_batch flush = {0};
        uint64_t scan_start = diag ? mem_diag_ns() : 0, work_start = ns[1] + ns[2] + ns[3];
        for (uint64_t off = 0; off < size; off += BLK) {
            if (indexed) {
                off = nvn_dirty_next_block(p->span, lo, size, off, BLK, p->stamp0);
                if (off == size) break;
            }
            uint64_t n = size - off < BLK ? size - off : BLK;
            if (!indexed && !nvn_dirty_since_span(p->span, lo + off, n, p->stamp0)) continue;
            SYNC_MEASURE(1, n, nvn_dirty_protect(lo + off, n));
            const uint8_t *src=lo+off;
            if (p->baseline_complete) {
                // Both partitions are multiples of the dirty block size.
                _Static_assert(POOL_BASELINE_PART%BLK==0,"baseline must hold whole dirty blocks");
                size_t len=n;
                uint8_t *base=pool_baseline_span(p,off,&len);
                SYNC_MEASURE(3,n,memcpy(base,src,n));
                baseline_bytes+=n;
                src=base;
            }
            SYNC_MEASURE(2, n, memcpy(p->shadow + off, src, n)); sync_bytes += n;
            pool_flush_add(&flush,p,off,off+n);
        }
        // A full merge already refreshed the baseline; only uploaded blocks changed. A pool synced again with no merge since (no completion) takes a full snapshot.
        if (diag) { ns[0] += mem_diag_ns() - scan_start - (ns[1] + ns[2] + ns[3] - work_start); amount[0] += size; }
        if (!p->baseline_complete) {
            if (diag) { int reason = p->flags & 0x2 ? 2 : 3; reason_count[reason]++; reason_bytes[reason] += size; }
            for (uint64_t off=0;off<size;) {
                size_t n=size-off;
                uint8_t *base=pool_baseline_span(p,off,&n);
                SYNC_MEASURE(3,n,memcpy(base,p->shadow+off,n));
                off+=n;
            }
            baseline_bytes+=size;
        }
        pool_flush_finish(&flush,p);
        p->baseline_complete = 0;
        p->stamp0 = p->stamp; p->stamp = st;
    }
    pthread_rwlock_unlock(&g_pool_mu);
    atomic_fetch_add_explicit(&g_sync_bytes, sync_bytes, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_baseline_upload_bytes, baseline_bytes, memory_order_relaxed);
    if (diag) for (unsigned k = 0; k < 4; k++) mem_diag_note(6 + k, mem_diag_ns() - ns[k], amount[k]);
    if (diag) mem_diag_baselines(reason_count, reason_bytes);
#undef SYNC_MEASURE
    static uint64_t n, last; if (++n % 600 == 0) { VKLOG("copied pools: %.1f MB synced in the last 600 submissions (%.2f MB each), %llu full copies so far", (g_sync_bytes - last) / 1048576.0, (g_sync_bytes - last) / 600.0 / 1048576.0, (unsigned long long)g_sync_full); last = g_sync_bytes; }
    return 1;
}
// Copied pools after a submission: merge GPU changes against their baseline, preserving independent CPU writes made after the sync. Never-synced pools are left alone.
// A CPU-uncached pool (vk_pool_set_flags) takes back only the ranges the submission's GPU writes covered (sub_gpu_wrote):
// copying 860 MB back after every submission held Unicorn Overlord to a few frames a second
struct vksub; static void pools_copy_back(const struct vksub *s);

// ---------------- submission slots ----------------
#define NSLOT 6
#define MAIN_CBS 32   // (allocated as used: DM_VK_PASS_SPLIT cuts inside passes as well)
// GPU time: a timestamp at the start and end of each submission's main command buffer (one queue: their sum is the time the GPU was busy)
static VkQueryPool g_tsq; uint64_t g_gpu_ns;
// Separate source-budget queries: two per main CB and one per upload CB.
// Existing guest counter and diagnostic timestamp semantics are unchanged.
#define BUDGET_QUERIES (3u * MAIN_CBS)
static VkQueryPool g_budget_q;
// Timestamp counters (ReportCounter TIMESTAMP): each writes a GPU timestamp where it is in the command stream (CQ per slot), and at completion it gets the guest
// clock now less how long before the submission's end the GPU passed it. They used to all get the completion time of their submission: a game timing its GPU
// work between two counters read 0 when both were in one submission and the gap between completions (our CPU replay included) when not. Xenoblade Chronicles 3
// sizes its frame by that time (dynamic resolution): its main pass went between 960x544 and 776x440 every few frames while the camera turned; with GPU times
// the size holds steady
enum { CQ = 64 };
static VkQueryPool g_cq;
#define SCRATCH_BLOCK (8u << 20)
typedef struct { VkBuffer b; VkDeviceMemory m; uint8_t *p; VkDeviceSize size, used, allocation; } scratch_blk;
typedef struct { int kind; volatile uint32_t *val; uint32_t mode, v; uint64_t addr; uint32_t type; int q; } post_op;   // q: a timestamp counter's query in g_cq, or -1
enum { GW_SUB = 64 };
typedef struct { uint64_t lo, hi; } pool_write_span;
struct vksub {
    VkCommandPool pool; VkCommandBuffer up, main; int up_used;
    VkCommandBuffer mains[MAIN_CBS]; int nmain_alloc, nmain_used, cb_err;
    VkCommandBuffer ups[MAIN_CBS]; int nup_alloc, nup_used; int nmain_sent;   // upload command buffers in order (one per part sent early), main buffers already submitted   // the submission's main command buffers in order (vk_cmd_split); main = the one being recorded
    vk_replay_span budget_groups[MAIN_CBS];
    unsigned budget_group_count;
    int budget_invalid;
    uint64_t fence;   // the fence this slot last committed with (0 = never)
    int ncq;          // timestamp counter queries used in this submission (g_cq)
    scratch_blk *blk; int nblk, capblk;
    VkDescriptorPool *dp; int ndp, capdp, dp_cur;
    uint32_t dp_used[9], dp_sets; int dp_counted; int no_ts;   // what pool dp_cur has given out (vk_alloc_set)
    post_op *post; int npost, cappost;
    int copied_pools;
    pool_write_span gw[GW_SUB]; int ngw, readback_ranges;   // GPU writes into pool memory in this submission (sub_gpu_wrote), for pools_copy_back: nearby ones merged, and once full each joins the nearest
};
static vksub_t g_slot[NSLOT]; static int g_cur = -1; uint64_t g_cmd_gen;   // g_cmd_gen: main command buffers begun (gfx_vk_exec.c bind cache)
static pthread_mutex_t g_df_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_df_cv = PTHREAD_COND_INITIALIZER;
static vk_retire_queue g_df;
// Share the retirement queue's reservation: idle releases must not require
// an unrelated future submission; an open submission must still complete.
static uint64_t pool_retire_fence(void) {
    pthread_mutex_lock(&g_df_mu);
    uint64_t fence = g_df.fence;
    pthread_mutex_unlock(&g_df_mu);
    return fence;
}
static uint64_t pool_merge_back(vkpool_t *p, uint64_t lo, uint64_t hi) {
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
    uint64_t bytes = 0;
    uint8_t after[4096];
    // A whole-pool copy overwrote new CPU data even outside GPU writes (reproduced with independent bytes in one cache line).
    for (uint64_t off = lo - p->lo, end = hi - p->lo; off < end; ) {
        size_t n = end - off < sizeof after ? (size_t)(end - off) : sizeof after;
        // Direct scans of mapped memory reached 1 s on Mali; stage once so byte comparisons use CPU memory.
        uint8_t *base=pool_baseline_span(p,off,&n);
        memcpy(after, p->shadow + off, n);
        const uint8_t *src = after; uint8_t *dst = (uint8_t *)(uintptr_t)(p->lo + off);
        if (memcmp(base, src, n)) {
            dm_guest_write_prepare(dst, n);
            for (size_t i = 0; i < n; ) {
                // Skip equal machine words using memcpy to permit unaligned
                // tracked ranges and avoid strict-aliasing violations.
                if (n-i >= sizeof(uint64_t)) {
                    uint64_t before, current;
                    memcpy(&before, base+i, sizeof before);
                    memcpy(&current, src+i, sizeof current);
                    if (before == current) { i += sizeof before; continue; }
                }
                if (base[i] == src[i]) { i++; continue; }
                size_t a = i++;
                while (i < n) {
                    // Only accelerate an established changed run. A zero
                    // byte in the XOR must end the run before that byte.
                    if (i-a>=4 && n-i >= sizeof(uint64_t)) {
                        uint64_t before,current;
                        memcpy(&before,base+i,sizeof before);
                        memcpy(&current,src+i,sizeof current);
                        uint64_t diff=before^current;
                        if (!((diff-0x0101010101010101ull)&~diff&0x8080808080808080ull)) {
                            i+=sizeof diff;
                            continue;
                        }
                    }
                    if (base[i]==src[i]) break;
                    i++;
                }
                memcpy(dst + a, src + a, i - a); memcpy(base + a, src + a, i - a); bytes += i - a;
            }
        }
        off += n;
    }
    if (diag) mem_diag_note(5, t, hi - lo);
    return bytes;
}
// Sort and merge once per certified submission. Each copied pool uses the
// same byte coverage for host merging and expands it separately to its atoms.
static unsigned pool_readback_union(pool_write_span *out, const pool_write_span *writes,
                                    unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        unsigned at = i;
        while (at && out[at-1].lo > writes[i].lo) {
            out[at] = out[at-1];
            at--;
        }
        out[at] = writes[i];
    }
    unsigned merged = 0;
    for (unsigned i = 0; i < count; i++) {
        if (merged && out[i].lo <= out[merged-1].hi) {
            if (out[i].hi > out[merged-1].hi) out[merged-1].hi = out[i].hi;
        } else out[merged++] = out[i];
    }
    return merged;
}

static uint64_t pool_invalidate_sparse(vkpool_t *p, const pool_write_span *writes,
                                       unsigned count) {
    if (!p->noncoherent || !count) return 0;
    uint64_t size=p->hi-p->lo, atom=V.props.limits.nonCoherentAtomSize;
    pool_write_span spans[GW_SUB];
    unsigned n=0;
    for (unsigned k=0;k<count;k++) {
        if (writes[k].lo>=p->hi) break;
        uint64_t lo=writes[k].lo>p->lo?writes[k].lo:p->lo;
        uint64_t hi=writes[k].hi<p->hi?writes[k].hi:p->hi;
        if (lo>=hi) continue;
        lo-=p->lo; hi-=p->lo;
        lo-=lo%atom;
        uint64_t pad=(atom-hi%atom)%atom;
        hi=pad>=size-hi?size:hi+pad;
        if (n && lo<=spans[n-1].hi) {
            if (hi>spans[n-1].hi) spans[n-1].hi=hi;
        } else spans[n++] = (pool_write_span){lo,hi};
    }
    if (!n) return 0;
    VkMappedMemoryRange ranges[GW_SUB];
    uint64_t bytes=0;
    for (unsigned i=0;i<n;i++) {
        ranges[i]=(VkMappedMemoryRange){VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,NULL,p->mem,
            spans[i].lo,spans[i].hi==size?VK_WHOLE_SIZE:spans[i].hi-spans[i].lo};
        bytes+=spans[i].hi-spans[i].lo;
    }
    int diag=mem_diag_on(); uint64_t t=diag?mem_diag_ns():0;
    VKCHK(vkInvalidateMappedMemoryRanges(V.dev,n,ranges));
    if (diag) mem_diag_note(4,t,bytes);
    return bytes;
}

static void pools_copy_back(const struct vksub *s) {
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0, bytes = 0;
    uint64_t invalidate_ns = 0, invalidate_calls = 0, invalidate_bytes = 0;
    pool_write_span merged[GW_SUB];
    const pool_write_span *writes = s->gw;
    unsigned write_count = s->ngw;
    if (s->readback_ranges && write_count > 1) {
        write_count = pool_readback_union(merged, writes, write_count);
        writes = merged;
    }
    const char *scan = getenv("DM_VK_POOL_DIRTY_SCAN");
    int indexed = !scan || atoi(scan) != 0;
    pthread_rwlock_rdlock(&g_pool_mu);
    unsigned count = indexed ? g_nshadow_pool : (unsigned)g_npool;
    for (unsigned i = 0; i < count; ++i) {
        vkpool_t *p = &g_pool[indexed ? g_pool_shadow[i] : i];
        if (!p->shadow || !p->synced || (!p->baseline && !p->baseline_parts)) continue;
        // Mali: full invalidation took 13 ms per submission. Only certified
        // range submissions may skip untouched cache atoms; unknown writers
        // retain the full allocation invalidate and original merge policy.
        if (p->noncoherent) {
            uint64_t start = diag ? mem_diag_ns() : 0, invalidated;
            if (s->readback_ranges) invalidated=pool_invalidate_sparse(p,writes,write_count);
            else {
                invalidated=p->hi-p->lo;
                if (invalidated) pool_cache_sync(p,1,0,invalidated);
            }
            if (diag && invalidated) { invalidate_ns += mem_diag_ns()-start; invalidate_calls++; invalidate_bytes += invalidated; }
        }
        if (!(p->flags & 0x2) && !s->readback_ranges) { bytes += pool_merge_back(p, p->lo, p->hi); p->baseline_complete = 1; continue; }
        // The baseline stays complete after a merge of the tracked ranges, for NVN CPU_UNCACHED pools too after a submission with an unknown writer: those pools
        // trust the tracked ranges, as before the baseline (an untracked GPU write stays in the GPU copy only and is merged with a later tracked range over it).
        // Taking a full snapshot at the next sync instead copied the whole pool before every submission: Unicorn Overlord's 860 MB CPU_UNCACHED pool, as before
        p->baseline_complete = 1;
        for (unsigned k = 0; k < write_count; k++) {
            if (s->readback_ranges && writes[k].lo >= p->hi) break;
            uint64_t lo = writes[k].lo > p->lo ? writes[k].lo : p->lo;
            uint64_t hi = writes[k].hi < p->hi ? writes[k].hi : p->hi;
            if (lo < hi) bytes += pool_merge_back(p, lo, hi);
        }
    }
    pthread_rwlock_unlock(&g_pool_mu);
    if (diag) {
        uint64_t total = mem_diag_ns() - t;
        mem_diag_note(2, t, bytes);
        mem_diag_copyback(total, invalidate_ns, invalidate_calls, invalidate_bytes);
        static uint64_t seen, narrowed; if (s->readback_ranges) narrowed++;
        if (++seen <= 3 || seen % 600 == 0) VKLOG("[memdiag] readback coverage: %llu range submissions / %llu total (others retain full cached-pool merges)", (unsigned long long)narrowed, (unsigned long long)seen);
    }
}
int vk_readback_ranges(void) { return g_cur >= 0 && g_slot[g_cur].readback_ranges; }
void vk_readback_unknown(void) { if (g_cur >= 0) g_slot[g_cur].readback_ranges = 0; }
static VkCommandBuffer g_slot_main_cb(void) { return g_slot[g_cur].main; }
// DM_VK_PASS_TIMES=1: a timestamp before and after every render pass (the replay's per-frame line then lists the passes that cost the most GPU time)
enum { PASSQ = 512 };   // passes (and dispatches) timed per submission
static VkQueryPool g_pq; static int g_pq_on = -1;
typedef struct { uint32_t w, h, fmt, draws, fidx; } pass_meta;   // fidx: the pass's place in its frame (submissions are cut every DM_VK_CB_DRAWS draws)
enum { FPASSQ = 512 }; static int g_fpass;   // passes of the frame so far
void vk_pass_frame(void) { g_fpass = 0; }   // a present: the next pass is the frame's first
static pass_meta g_pmeta[NSLOT][PASSQ]; static int g_npass[NSLOT];
static pthread_mutex_t g_pass_stats_mu=PTHREAD_MUTEX_INITIALIZER;
static double g_pacc[FPASSQ]; static uint32_t g_pcnt[FPASSQ]; static pass_meta g_plast[FPASSQ]; static int g_pmax;   // by the pass's place in its frame (the completion thread adds)
static int pass_times_on(void) { if (g_pq_on < 0) { const char *e = getenv("DM_VK_PASS_TIMES"); g_pq_on = e && atoi(e); } return g_pq_on && g_pq; }
void vk_pass_ts(int end, uint32_t w, uint32_t h, uint32_t fmt, uint32_t draws) {
    if (!pass_times_on() || g_cur < 0) return; int *n = &g_npass[g_cur]; if (*n >= PASSQ) return;
    vkCmdWriteTimestamp(g_slot_main_cb(), end ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_pq, (uint32_t)(g_cur * PASSQ * 2 + *n * 2 + end));
    if (end) { g_pmeta[g_cur][*n] = (pass_meta){w, h, fmt, draws, (uint32_t)(g_fpass < FPASSQ - 1 ? g_fpass : FPASSQ - 1)}; (*n)++; g_fpass++; }
}
void vk_pass_report(void) {   // the most expensive passes since the last report, then the counters start again
    if (!pass_times_on()) return;
    double acc[FPASSQ]; uint32_t cnt[FPASSQ]; pass_meta last[FPASSQ]; int idx[FPASSQ];
    pthread_mutex_lock(&g_pass_stats_mu);
    int m=g_pmax;
    memcpy(acc,g_pacc,sizeof acc); memcpy(cnt,g_pcnt,sizeof cnt); memcpy(last,g_plast,sizeof last);
    memset(g_pacc,0,sizeof g_pacc); memset(g_pcnt,0,sizeof g_pcnt); g_pmax=0;
    pthread_mutex_unlock(&g_pass_stats_mu);
    for (int i = 0; i < m; i++) idx[i] = i;
    for (int i = 0; i < m; i++) for (int j = i + 1; j < m; j++) if (cnt[idx[j]] && (!cnt[idx[i]] || acc[idx[j]] / cnt[idx[j]] > acc[idx[i]] / cnt[idx[i]])) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
    double tot = 0; for (int i = 0; i < m; i++) if (cnt[i]) tot += acc[i] / cnt[i];
    char b[3000]; int o = snprintf(b, sizeof b, "passes by GPU time (%d passes, %.2f ms in passes per frame):", m, tot);
    for (int i = 0; i < m && i < 20 && o < (int)sizeof b - 80; i++) { int k = idx[i]; if (!cnt[k]) continue;
        if (last[k].fmt == PT_DISPATCH) o += snprintf(b + o, sizeof b - (size_t)o, " #%d %.2f ms (dispatch %ux%ux%u);", k, acc[k] / cnt[k], last[k].w, last[k].h, last[k].draws);
        else o += snprintf(b + o, sizeof b - (size_t)o, " #%d %.2f ms (%ux%u fmt %u, %u draws over %u px wide);", k, acc[k] / cnt[k], last[k].w, last[k].h, last[k].fmt, last[k].draws & 0xffff, last[k].draws >> 16); }
    { extern uint64_t g_nvn_discards[2]; static uint64_t pd0, pd1; o += snprintf(b + o, sizeof b - (size_t)o, " discards since: colour %llu, depth %llu", (unsigned long long)(g_nvn_discards[0] - pd0), (unsigned long long)(g_nvn_discards[1] - pd1)); pd0 = g_nvn_discards[0]; pd1 = g_nvn_discards[1]; }
    VKLOG("%s", b);
}
// one submission at a time: the game's (hle_nvn.c holds its own lock around them) and the backend's own (texel readback, present)
static pthread_mutex_t g_sub_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_fence;   // fence of the last commit
static VkSemaphore g_timeline;   // submission f signals the value f (V.has_timeline), else g_fring[f % NFRING]
#define NFRING 16   // more than the submissions in flight (NSLOT: mtl_sub_begin's slot_recycle waits for the slot's last one)
static VkFence g_fring[NFRING];
static pthread_mutex_t g_done_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_done_cv, g_guest_done_cv, g_slot_ready_cv;
static uint64_t g_done, g_guest_done, g_gpu_done, g_slot_ready;
static unsigned g_slot_waiters, g_done_waiters, g_guest_waiters; // protected by g_done_mu

static int completion_wait_init(void) {
    pthread_condattr_t attr;
    int rc = pthread_condattr_init(&attr);
    if (rc) return rc;
    rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (!rc) {
        rc = pthread_cond_init(&g_done_cv, &attr);
        if (!rc) {
            rc = pthread_cond_init(&g_guest_done_cv, &attr);
            if (!rc) {
                rc = pthread_cond_init(&g_slot_ready_cv, &attr);
                if (rc) pthread_cond_destroy(&g_guest_done_cv);
            }
            if (rc) pthread_cond_destroy(&g_done_cv);
        }
    }
    pthread_condattr_destroy(&attr);
    return rc;
}

static void slots_init(void) {
    VkSemaphoreTypeCreateInfo ti = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ti};
    if (V.has_timeline) VKCHK(vkCreateSemaphore(V.dev, &si, NULL, &g_timeline));
    else for (int i = 0; i < NFRING; i++) { VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VKCHK(vkCreateFence(V.dev, &fi, NULL, &g_fring[i])); }
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * NSLOT};
    if (V.timestamp_bits && V.props.limits.timestampComputeAndGraphics && vkCreateQueryPool(V.dev, &qi, NULL, &g_tsq)) g_tsq = VK_NULL_HANDLE;
    VkQueryPoolCreateInfo bqi={VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,NULL,0,VK_QUERY_TYPE_TIMESTAMP,NSLOT*BUDGET_QUERIES};
    if(V.timestamp_bits && V.props.limits.timestampComputeAndGraphics && vkCreateQueryPool(V.dev,&bqi,NULL,&g_budget_q))g_budget_q=VK_NULL_HANDLE;
    VkQueryPoolCreateInfo cqi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, NSLOT * CQ};
    if (!g_tsq || vkCreateQueryPool(V.dev, &cqi, NULL, &g_cq)) g_cq = VK_NULL_HANDLE;
    { const char *e = getenv("DM_VK_PASS_TIMES"); if (V.timestamp_bits && V.props.limits.timestampComputeAndGraphics && e && atoi(e)) { VkQueryPoolCreateInfo pq = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, NSLOT * PASSQ * 2}; if (vkCreateQueryPool(V.dev, &pq, NULL, &g_pq)) g_pq = VK_NULL_HANDLE; } }
    for (int i = 0; i < NSLOT; i++) {
        // not TRANSIENT, and reset by command buffer (see slot_recycle)
        VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf};
        VKCHK(vkCreateCommandPool(V.dev, &ci, NULL, &g_slot[i].pool));
        VkCommandBuffer cb[2]; VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_slot[i].pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
        VKCHK(vkAllocateCommandBuffers(V.dev, &ai, cb)); g_slot[i].up = g_slot[i].ups[0] = cb[0]; g_slot[i].main = g_slot[i].mains[0] = cb[1]; g_slot[i].nmain_alloc = 1; g_slot[i].nup_alloc = 1;
    }
}
uint64_t vk_fence_done(void) { return __atomic_load_n(&g_done, __ATOMIC_ACQUIRE); }   // written under g_done_mu (for the waiters) with a release store
// Timeline waiters and the ordered completion owner publish execution proof.
// It is suitable for readiness estimates, never for guest memory or reuse.
uint64_t vk_gpu_execution_done(void) { return __atomic_load_n(&g_gpu_done, __ATOMIC_ACQUIRE); }
// Publish execution proof monotonically: another waiter may already have
// observed a later timeline value. This never advances guest or slot state.
static void gpu_execution_publish(uint64_t fence) {
    uint64_t old=vk_gpu_execution_done();
    while (old<fence && !__atomic_compare_exchange_n(&g_gpu_done,&old,fence,1,__ATOMIC_RELEASE,__ATOMIC_RELAXED)) {}
}
// At most one optional query per observed backlog. A successful query can
// eliminate multiple waits. Recoverable query failures fall back to waiting;
// an explicit device loss must stop the completion owner before publication.
static VkResult gpu_execution_probe(uint64_t fence,uint64_t tail,uint64_t *probe_after) {
    if (fence<=*probe_after || tail<fence || tail-fence<2 || vk_gpu_execution_done()>=fence) return VK_SUCCESS;
    *probe_after=tail;
    uint64_t value=0;
    VkResult result=vkGetSemaphoreCounterValue(V.dev,g_timeline,&value);
    if (result==VK_SUCCESS) gpu_execution_publish(value<tail?value:tail);
    return result;
}
// Guest bytes are visible after GPU execution, copied-pool readback and
// guest post-operations. Command and descriptor reuse still uses g_done.
static uint64_t guest_memory_done(void) {
    return __atomic_load_n(&g_guest_done, __ATOMIC_ACQUIRE);
}
int mtl_wait(uint64_t fence, uint64_t timeout_ns);
int mtl_wait_guest(uint64_t fence, uint64_t timeout_ns);
// Without timeline semaphores only the completion thread waits on the ring's fences, in submission order (a fence tells nothing of the submissions before
// it); everyone else waits for the completion thread to pass the fence (g_done), so a fence is never waited on while the commit resets it for reuse
static _Atomic int g_replay_failure;
static void replay_wake_workers(void);
int vk_replay_failure(void) {
    return atomic_load_explicit(&g_replay_failure, memory_order_acquire);
}

static void replay_fail(const char *source, VkResult result) {
    int expected = VK_SUCCESS;
    if (!atomic_compare_exchange_strong(&g_replay_failure, &expected, result)) return;
    VKLOG("[RED] %s failed (%d); replay stopped with pending work retained", source, result);
    // A failed wait does not retire any work. Wake callers so they can
    // decline reads, descriptor resets and subsequent queue submissions.
    pthread_mutex_lock(&g_done_mu);
    pthread_cond_broadcast(&g_done_cv);
    pthread_cond_broadcast(&g_guest_done_cv);
    pthread_cond_broadcast(&g_slot_ready_cv);
    pthread_mutex_unlock(&g_done_mu);
    replay_wake_workers();
}

static int wait_fence(uint64_t f) {
    if (!f) return 1;
    if (!V.has_timeline) return mtl_wait(f, ~0ull);
    // Execution proof only: never substitute this for guest publication
    // or the command/descriptor retirement wait.
    if (vk_gpu_execution_done()>=f) return 1;
    VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &g_timeline, &f};
    VkResult result = vkWaitSemaphores(V.dev, &wi, VK_REQUIRED_FENCE_WAIT_NS);
    if (result != VK_SUCCESS) replay_fail("GPU timeline wait", result);
    else gpu_execution_publish(f);
    return result == VK_SUCCESS;
}
// The slot's command buffers are reset on the completion thread once its submission is done (completion_main), not when the replay begins them again: an
// implicit reset at vkBeginCommandBuffer took 7% of Xenoblade Chronicles 3's replay thread at a submission's start and more at every part (its battles
// replay ~3,000 draws a frame on a thread that is the frame's limit). The slot is then taken only after the completion thread has passed it (mtl_wait, g_done)
// rather than as soon as the GPU has. DM_VK_X_NOPRERESET=1 (start-up): reset as they are begun
static int g_prereset = -1;
static void budget_main_begin(vksub_t *s) {
    if(!g_budget_q)return;
    uint32_t q=(uint32_t)g_cur*BUDGET_QUERIES+2u*(s->nmain_used-1);
    vkCmdResetQueryPool(s->main,g_budget_q,q,2);
    vkCmdWriteTimestamp(s->main,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,g_budget_q,q);
}
static void budget_main_end(vksub_t *s) {
    if(g_budget_q)vkCmdWriteTimestamp(s->main,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,g_budget_q,
        (uint32_t)g_cur*BUDGET_QUERIES+2u*(s->nmain_used-1)+1u);
}
static void budget_upload_begin(vksub_t *s) {
    if(!g_budget_q)return;
    uint32_t q=(uint32_t)g_cur*BUDGET_QUERIES+2u*MAIN_CBS+s->nup_used-1;
    vkCmdResetQueryPool(s->up,g_budget_q,q,1);
    vkCmdWriteTimestamp(s->up,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,g_budget_q,q);
}
// One interval for each actual queue submit, starting with its upload if
// present, ending with its last main CB. Never include a CPU gap to a
// later early-submit part in the same interval.
static void budget_group(vksub_t *s,int early) {
    if(!g_budget_q)return;
    if(s->budget_group_count>=MAIN_CBS||s->nmain_sent>=s->nmain_used||
        (early&&s->nmain_used-s->nmain_sent!=1)) {s->budget_invalid=1;return;}
    s->budget_groups[s->budget_group_count++]=(vk_replay_span){
        .first=s->up_used?2u*MAIN_CBS+s->nup_used-1:2u*s->nmain_sent,
        .last=2u*(s->nmain_used-1)+1};
}

static int slot_requires_retirement(const vksub_t *s) {
    // A GPU wait alone does not protect host reads from the next submission
    // resetting the slot's frame, guest-counter, pass, or budget queries.
    return !V.has_timeline || g_prereset || s->copied_pools || g_tsq || g_pq || g_budget_q;
}

// Reset only the used descriptor-pool prefix. Successful background
// retirement clears the cursor, making the replay-side fallback a no-op.
static int slot_reset_descriptors(vksub_t *s) {
    // Allocation walks the pools in order and records its last attempted
    // pool in dp_counted. A smaller replay needs no resets past that point.
    for (int i = 0; i < s->ndp && i <= s->dp_counted; i++) {
        VkResult result = vkResetDescriptorPool(V.dev, s->dp[i], 0);
        if (result != VK_SUCCESS) {
            replay_fail("Vulkan descriptor pool reset", result);
            return 0;
        }
    }
    s->dp_cur = 0; s->dp_counted = -1;
    return 1;
}

// Only the replay-slot owner uses this boundary. All external waiters
// continue to consume the full retirement watermark through mtl_wait.
static int slot_wait_ready(uint64_t fence) {
    if (__atomic_load_n(&g_slot_ready,__ATOMIC_ACQUIRE)>=fence) return 1;
    if (vk_replay_failure()) return 0;
    struct timespec dl;
    if (clock_gettime(CLOCK_MONOTONIC,&dl)) {
        replay_fail("Replay slot wait clock",VK_ERROR_UNKNOWN);
        return 0;
    }
    uint64_t ns=(uint64_t)dl.tv_nsec+VK_REQUIRED_FENCE_WAIT_NS;
    dl.tv_sec+=(time_t)(ns/1000000000ull);dl.tv_nsec=(long)(ns%1000000000ull);
    pthread_mutex_lock(&g_done_mu); ++g_slot_waiters;
    while (g_slot_ready<fence&&!vk_replay_failure())
        if (pthread_cond_timedwait(&g_slot_ready_cv,&g_done_mu,&dl)) break;
    int ok=g_slot_ready>=fence; --g_slot_waiters;
    pthread_mutex_unlock(&g_done_mu);
    if (!ok && !vk_replay_failure()) replay_fail("Replay slot readiness timeout",VK_TIMEOUT);
    return ok;
}
static void slot_publish_ready(uint64_t fence) {
    pthread_mutex_lock(&g_done_mu);
    if(fence>g_slot_ready) {
        __atomic_store_n(&g_slot_ready,fence,__ATOMIC_RELEASE);
        if(g_slot_waiters)pthread_cond_broadcast(&g_slot_ready_cv);
    }
    pthread_mutex_unlock(&g_done_mu);
}
static int slot_recycle(vksub_t *s, uint64_t *wait_end) {   // the GPU has passed this slot's last submission: free what it held, rewind its allocators
    if (g_prereset < 0) { const char *e = getenv("DM_VK_X_NOPRERESET"); g_prereset = !(e && atoi(e)); }
    if (!(slot_requires_retirement(s) ? slot_wait_ready(s->fence) : wait_fence(s->fence)))
        return 0;
    if (wait_end) *wait_end = mem_diag_ns();
    // A burst of uploads can leave unused slabs in any driver path.
    // Native BC keeps the recently used working set, trimming only idle
    // capacity under fresh pressure. Preserve the existing CPU-BC policy.
    int cpu_bc=!V.has_bc || V.bc_cpu_mask;
    uint64_t stamp = atomic_load_explicit(&g_bc_low_ns, memory_order_acquire);
    uint64_t available = atomic_load_explicit(&g_bc_available_kb, memory_order_relaxed);
    // Admission uses one atomic observation; the KiB value is diagnostic only.
    // Missing or non-low samples do not need a clock read on every replay.
    int pressure = s->nblk && stamp && nx_bc_pressure_fresh(stamp, mem_diag_ns());
    if ((cpu_bc || pressure) && s->nblk &&
        __atomic_load_n(&g_slot_ready,__ATOMIC_ACQUIRE) >= s->fence) {
        VkDeviceSize kept = 0, freed = 0;
        int n = 0;
        for (int i = 0; i < s->nblk; ++i) {
            scratch_blk b = s->blk[i];
            // Large slabs unused by the last submission have no immediate
            // reuse value. Under pressure keep at most 16 MiB per slot.
            if (nx_vk_scratch_trim(b.allocation, b.used, kept, SCRATCH_BLOCK, pressure,cpu_bc)) {
                vkUnmapMemory(V.dev, b.m);
                vkDestroyBuffer(V.dev, b.b, NULL);
                vkFreeMemory(V.dev, b.m, NULL);
                freed += b.allocation;
                if(cpu_bc)atomic_fetch_sub_explicit(&g_bc_scratch_bytes, b.allocation, memory_order_relaxed);
            } else {
                kept += b.allocation;
                b.used = 0;
                s->blk[n++] = b;
            }
        }
        s->nblk = n;
        if (freed >= (8ull << 20))
            VKLOG("Vulkan scratch trim: freed=%llu kept=%llu pressure=%d available=%llu",
                  (unsigned long long)freed, (unsigned long long)kept,
                  pressure, (unsigned long long)(available * 1024));
    } else for (int i = 0; i < s->nblk; i++) s->blk[i].used = 0;
    if (!slot_reset_descriptors(s)) return 0;
    // The pool is not reset: each command buffer is reset as it is begun again (the pool allows it). A reset of the transient pool made Adreno's driver free the
    // command memory and map it again as the next submission grew (ioctl, mmap and munmap): in Xenoblade Chronicles 3's battles the submission's start took 21%
    // of the replay thread, now 9%, and frames went from about 42 to 38 ms
    return 1;
}
static vksub_t *cur(void) { if (g_cur < 0) die("[vk] no open submission"); return &g_slot[g_cur]; }
int vk_sub_open(void) { return g_cur >= 0; }
// A long submission is recorded into several command buffers, submitted together in order: Adreno's driver refuses a command buffer past some size at
// vkEndCommandBuffer (VK_ERROR_OUT_OF_HOST_MEMORY), which NEO's handheld frames reached at about the 712th draw. The caller has ended the render pass.
static void vk_cmd_split_(void);
static void pools_readback_barrier(VkCommandBuffer cb, int copied_pools);
void vk_cmd_split(void) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    vk_cmd_split_(); if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[6] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } }
static void vk_cmd_split_(void) {
    if (vk_replay_failure()) return;
    vksub_t *s = cur(); if (s->nmain_used == MAIN_CBS || s->nup_used == MAIN_CBS) return;
    pools_readback_barrier(s->main, s->copied_pools);
    budget_main_end(s);
    if (vkEndCommandBuffer(s->main) < 0) { s->cb_err = 1; static int n; if (n++ < 3) VKLOG("[RED] a part of a long submission was refused at its end (part %d)", s->nmain_used); }
    // what is recorded so far goes to the GPU now, as a submission of its own (with its uploads first): Adreno refuses a single submission past about
    // 700 draws (NEO's handheld frames: VK_ERROR_OUT_OF_HOST_MEMORY at vkEndCommandBuffer whatever the draws were, and in one command buffer or several)
    const char *se = getenv("DM_VK_SUBMIT_SPLIT"); int send = !(se && !atoi(se));   // on unless DM_VK_SUBMIT_SPLIT=0
    if (send && !s->cb_err) {
        VkCommandBuffer cbs[2]; uint32_t n = 0;
        if (s->up_used) { vk_img_barrier_all(s->up); if (vkEndCommandBuffer(s->up) < 0) s->cb_err = 1; cbs[n++] = s->up; }
        cbs[n++] = s->main;
        if (!s->cb_err) {
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, n, cbs, 0, NULL};
            uint64_t submit_start=mem_diag_ns();
            pthread_mutex_lock(&g_vk_queue_mu);
            uint64_t submit_lock=mem_diag_ns();
            VkResult r = vk_replay_failure();
            if (r == VK_SUCCESS) r = vkQueueSubmit(V.q, 1, &si, VK_NULL_HANDLE);
            uint64_t submit_end=mem_diag_ns();
            vk_submit_timing_add(&g_replay_submit_timing[1],submit_start,submit_lock,submit_end,n);
            pthread_mutex_unlock(&g_vk_queue_mu);
            if (submit_end-submit_start>=25000000ull && vk_pass_dump_user_active())
                vk_diag_summary("[perf] REPLAY_PART_STALL source=%llu lock_ns=%llu driver_ns=%llu",
                      (unsigned long long)vk_replay_current_source(),
                      (unsigned long long)(submit_lock-submit_start), (unsigned long long)(submit_end-submit_lock));
            if (r != VK_SUCCESS) {
                replay_fail("Vulkan partial replay submit", r);
                return;
            }
            { static int n; if (n++ < 3) VKLOG("a long submission: part %d sent early", s->nmain_used); }
            budget_group(s,1);
            s->nmain_sent = s->nmain_used;
            if (s->up_used) {   // the next part records its uploads into a fresh upload buffer
                if (s->nup_used == s->nup_alloc) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, s->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
                    VKCHK(vkAllocateCommandBuffers(V.dev, &ai, &s->ups[s->nup_alloc])); s->nup_alloc++; }
                s->up = s->ups[s->nup_used++]; s->up_used = 0;
            }
        }
    }
    if (s->nmain_used == s->nmain_alloc) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, s->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VKCHK(vkAllocateCommandBuffers(V.dev, &ai, &s->mains[s->nmain_alloc])); s->nmain_alloc++; }
    s->main = s->mains[s->nmain_used++];
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++;
    budget_main_begin(s);
}   // outside a submission nothing may be recorded (present, a pool finalized between frames)
VkCommandBuffer vk_cmd(void) { return cur()->main; }
int vk_cmd_parts_left(void) { vksub_t *s = cur(); return MAIN_CBS - (s->nmain_used > s->nup_used ? s->nmain_used : s->nup_used); }   // parts vk_cmd_split can still begin (gfx_vk_exec.c pass splits)
uint64_t g_up_gen;   // upload command buffers begun (gfx_vk_tex.c lin_copy: once per upload buffer)
VkCommandBuffer vk_upload_cmd(void) {
    vksub_t *s = cur();
    if (!s->up_used) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; VKCHK(vkBeginCommandBuffer(s->up, &bi)); s->up_used = 1; g_up_gen++; budget_upload_begin(s); }
    return s->up;
}
// All callers require a usable mapped span. Reject invalid arithmetic before
// recording a GPU operation; never wrap into a smaller allocation.
static int scratch_span(VkDeviceSize used,VkDeviceSize size,VkDeviceSize n,
                        VkDeviceSize align,VkDeviceSize *offset) {
    if (!align || (align&(align-1)) || used>size || used>UINT64_MAX-(align-1)) return 0;
    VkDeviceSize o=(used+align-1)&~(align-1);
    if (o>size || n>size-o || o>SIZE_MAX || n>SIZE_MAX-o) return 0;
    *offset=o;return 1;
}
static int scratch_size(VkDeviceSize n,VkDeviceSize block,VkDeviceSize *size) {
    if (!block || n>UINT64_MAX-0xffffull) return 0;
    VkDeviceSize rounded=n>block?(n+0xffffull)&~0xffffull:block;
    if (!rounded || rounded>SIZE_MAX) return 0;
    *size=rounded;return 1;
}
void *vk_scratch(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    void *p=vk_scratch_try(n,align,buf,off);
    if (!p) die("[vk] mandatory scratch allocation failed");
    return p;
}
void *vk_scratch_try(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    vksub_t *s = cur(); if (!align) align = 16;
    if ((align&(align-1)) || n>SIZE_MAX) die("[vk] invalid scratch size/alignment");
    for (int i = 0; i < s->nblk; i++) {
        scratch_blk *b = &s->blk[i]; VkDeviceSize o;
        if (scratch_span(b->used,b->size,n,align,&o)) { b->used = o + n; *buf = b->b; *off = o; return b->p + o; }
    }
    static VkDeviceSize blk = 0; if (!blk) { const char *e = getenv("DM_VK_SCRATCH_MB"); blk = e && atoi(e) > 0 ? (VkDeviceSize)atoi(e) << 20 : SCRATCH_BLOCK; }
    VkDeviceSize block_size;
    if (!scratch_size(n,blk,&block_size)) die("[vk] scratch block size overflow");
    if (s->nblk == s->capblk) {
        if (s->capblk>INT_MAX/2) die("[vk] scratch block count overflow");
        int cap=s->capblk?2*s->capblk:8;
        if ((size_t)cap>SIZE_MAX/sizeof *s->blk) die("[vk] scratch metadata size overflow");
        scratch_blk *next=realloc(s->blk,(size_t)cap*sizeof *next);
        if (!next) return NULL;
        s->blk=next;s->capblk=cap;
    }
    // Publish the block and charge its allocation only after mapping succeeds.
    scratch_blk b = {.size=block_size};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, b.size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VkResult r=vkCreateBuffer(V.dev, &bi, NULL, &b.b);
    if (r!=VK_SUCCESS) goto fail;
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b.b, &req);
    uint32_t type=vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    if (type==UINT32_MAX) { r=VK_ERROR_OUT_OF_DEVICE_MEMORY; goto fail_buffer; }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type};
    r=vkAllocateMemory(V.dev, &ai, NULL, &b.m);
    if (r!=VK_SUCCESS) goto fail_buffer;
    r=vkBindBufferMemory(V.dev, b.b, b.m, 0);
    if (r!=VK_SUCCESS) goto fail_memory;
    void *m; r=vkMapMemory(V.dev, b.m, 0, VK_WHOLE_SIZE, 0, &m);
    if (r!=VK_SUCCESS) goto fail_memory;
    b.p=m; b.allocation=req.size; b.used=n;
    s->blk[s->nblk++]=b;
    if (!V.has_bc || V.bc_cpu_mask) atomic_fetch_add_explicit(&g_bc_scratch_bytes, req.size, memory_order_relaxed);
    *buf=b.b; *off=0; return b.p;
fail_memory:
    vkDestroyBuffer(V.dev,b.b,NULL);
    vkFreeMemory(V.dev,b.m,NULL);
    goto fail;
fail_buffer:
    vkDestroyBuffer(V.dev,b.b,NULL);
fail:
    if (r!=VK_ERROR_OUT_OF_HOST_MEMORY && r!=VK_ERROR_OUT_OF_DEVICE_MEMORY && r!=VK_ERROR_MEMORY_MAP_FAILED)
        VKCHK(r);
    return NULL;
}
// Deferred GPU object destruction never waits on a game/replay thread.
// All frees share one ordered queue, so dependent views remain ordered
// before backing objects. A submission reserves its retirement fence
// before recording; idle frees use the most recently reserved fence.
static void df_destroy(vk_retire_entry *d) {
    if (d->kind == 0) { vkDestroyBuffer(V.dev, (VkBuffer)d->a, NULL); if (d->b) vkFreeMemory(V.dev, (VkDeviceMemory)d->b, NULL); }
    else if (d->kind == 1) { vkDestroyImage(V.dev, (VkImage)d->a, NULL); if (d->b) vkFreeMemory(V.dev, (VkDeviceMemory)d->b, NULL); }
    else if (d->kind == 4) { void img_sub_free_(void *); vkDestroyImage(V.dev, (VkImage)d->a, NULL); img_sub_free_(d->b); }
    else if (d->kind == 2) vkDestroyImageView(V.dev, (VkImageView)d->a, NULL);
    else if (d->kind == 3) vkDestroyBufferView(V.dev, (VkBufferView)d->a, NULL);
    else if (d->kind == 5) vk_rs_variant_destroy((vk_rs_variant *)d->a);
    else if (d->kind == 6) zcf_destroy_retired((zcf_retired *)d->a);
    else if (d->kind == 7) vkDestroyPipeline(V.dev, (VkPipeline)d->a, NULL);
    else if (d->kind == 8) slab_destroy_retired(d->a);
    if (d->pool_bytes) atomic_fetch_sub_explicit(&g_pool_retiring_bytes, d->pool_bytes, memory_order_relaxed);
}
// A deferred free can target a reserved, not yet submitted fence. Unlike
// replay slot reuse, waiting here must not impose a GPU-hang deadline.
static int df_wait_ready(uint64_t fence) {
    if (__atomic_load_n(&g_slot_ready,__ATOMIC_ACQUIRE)>=fence) return 1;
    if (vk_replay_failure()) return 0;
    pthread_mutex_lock(&g_done_mu); ++g_slot_waiters;
    int rc=0;
    while (g_slot_ready<fence && !vk_replay_failure() && !rc)
        rc=pthread_cond_wait(&g_slot_ready_cv,&g_done_mu);
    int ok=g_slot_ready>=fence; --g_slot_waiters;
    pthread_mutex_unlock(&g_done_mu);
    if (rc && !ok) replay_fail("Resource retirement wait",VK_ERROR_UNKNOWN);
    return ok;
}
static void *df_main(void *unused) {
    (void)unused; pthread_setname_np(pthread_self(), "dm-vk-retire"); crash_thread_init();
    for (;;) {
        pthread_mutex_lock(&g_df_mu);
        while (!g_df.head && !vk_replay_failure()) pthread_cond_wait(&g_df_cv, &g_df_mu);
        if (vk_replay_failure()) { pthread_mutex_unlock(&g_df_mu); break; }
        uint64_t fence = g_df.head->fence;
        pthread_mutex_unlock(&g_df_mu);
        // Slot readiness proves GPU completion, guest effects and all
        // slot-owned query reads/resets. CPU-only aggregates hold no objects.
        if (!df_wait_ready(fence)) return NULL;
        for (;;) {
            pthread_mutex_lock(&g_df_mu);
            // Bound mutex hold time while amortizing queue handoffs.
            // Destroy strictly in FIFO order outside the producer lock.
            vk_retire_entry *d = vk_retire_pop_prefix(&g_df, __atomic_load_n(&g_slot_ready,__ATOMIC_ACQUIRE),64);
            pthread_mutex_unlock(&g_df_mu);
            if (!d) break;
            while (d) {
                vk_retire_entry *next=d->next;
                df_destroy(d);
                free(d);
                d=next;
            }
        }
    }
    return NULL;
}
static void df_add_charged(int kind, void *a, void *b, uint64_t pool_bytes) {
    vk_retire_entry *d = malloc(sizeof *d);
    if (!d) die("[RED] [vk] deferred resource retirement allocation failed");
    *d = (vk_retire_entry){.kind=kind, .a=a, .b=b, .pool_bytes=pool_bytes};
    pthread_mutex_lock(&g_df_mu);
    if (pool_bytes) atomic_fetch_add_explicit(&g_pool_retiring_bytes, pool_bytes, memory_order_relaxed);
    int wake=!g_df.head;
    vk_retire_push(&g_df,d);
    if(wake)pthread_cond_signal(&g_df_cv);
    pthread_mutex_unlock(&g_df_mu);
}
static void df_add(int kind, void *a, void *b) { df_add_charged(kind, a, b, 0); }
// Preserve FIFO order with all prior buffer-view retirements. The slab
// charge remains in g_slab_bytes, so do not double-charge pool retirement.
static void slab_defer_destroy(slab_t *s) { df_add(8, s, NULL); }
static void pool_defer_free_buffer(VkBuffer buf, VkDeviceMemory mem, uint64_t allocation_bytes) {
    df_add_charged(0, (void *)buf, (void *)mem, allocation_bytes);
}
// Cache entries use the same FIFO as dependent VkBufferViews. Enqueue
// outside g_zcf_mu; the worker drops the charge only after all driver calls.
static void zcf_defer_free(const zcfree_t *e,int charged) {
    zcf_retired *r = malloc(sizeof *r);
    if (!r) die("[RED] [vk] retained pool retirement allocation failed");
    *r = (zcf_retired){*e,charged};
    df_add_charged(6, r, NULL, charged ? 0 : e->allocation_bytes);
}
// Image memory. Small images share blocks: each allocation the driver makes is a mapping of the process (Adreno maps them all), and a game with thousands of textures
// ran towards the kernel's per-process mapping limit (Xenoblade Chronicles 3: about 9,400 driver mappings in its first area, 2,216 of them 172 KB). Images up to
// IMG_SLOT_MAX take a slot of a block (64 slots, 2 MB to IMG_BLOCK bytes), in size classes 2^(k/2) x 4 KB apart (a slot is at most 41% larger than the image); larger ones, or
// ones that need more than 4 KB alignment, get memory of their own
enum { IMG_CLASSES = 18, IMG_BLOCK = 32 << 20 };
#define IMG_SLOT_MAX ((VkDeviceSize)2 << 20)
typedef struct imgblk { VkDeviceMemory m; VkDeviceSize stride; uint32_t type, cls, nslot, nfree; uint64_t bits[128]; struct imgblk *next; } imgblk;   // bits: 1 = slot free
typedef struct { imgblk *b; uint32_t slot; } imgsub;
static imgblk *g_imgblk[IMG_CLASSES]; static pthread_mutex_t g_imgblk_mu = PTHREAD_MUTEX_INITIALIZER;
// Suballocations are returned only after image destruction by retirement.
// Detach exclusively empty blocks under the allocator lock and free outside.
static void bc_img_blocks_pressure(int pressure,int report_bc) {
    uint64_t reserved = 0, occupied = 0, freed = 0;
    imgblk *retired = NULL;
    if (pthread_mutex_trylock(&g_imgblk_mu)) return;
    for (unsigned c = 0; c < IMG_CLASSES; ++c) {
        imgblk **p = &g_imgblk[c];
        while (*p) {
            imgblk *b = *p;
            uint64_t bytes = (uint64_t)b->nslot * b->stride;
            if (pressure && nx_bc_image_block_empty(b->nslot, b->nfree)) {
                *p = b->next;
                b->next = retired;
                retired = b;
                freed += bytes;
            } else {
                reserved += bytes;
                occupied += (uint64_t)(b->nslot - b->nfree) * b->stride;
                p = &b->next;
            }
        }
    }
    pthread_mutex_unlock(&g_imgblk_mu);
    while (retired) {
        imgblk *b = retired;
        retired = b->next;
        vkFreeMemory(V.dev, b->m, NULL);
        free(b);
    }
    if (!report_bc) {
        if (freed) VKLOG("[mem] Vulkan empty image slabs released %.1f MB under critical pressure",freed/1048576.0);
        return;
    }
    // These are different ownership layers: cache requirements overlap slabs.
    uint64_t live[7], peak[7];
    vk_bc_cache_requirements(live, peak);
    VKLOG("BC memory: available_kb=%llu pressure=%d scratch_alloc=%llu image_slabs=%llu slab_occupied=%llu slab_freed=%llu",
          (unsigned long long)atomic_load_explicit(&g_bc_available_kb, memory_order_relaxed), pressure,
          (unsigned long long)atomic_load_explicit(&g_bc_scratch_bytes, memory_order_relaxed),
          (unsigned long long)reserved, (unsigned long long)occupied, (unsigned long long)freed);
    VKLOG("BC cache requirement bytes: BC1=%llu BC2=%llu BC3=%llu BC4=%llu BC5=%llu BC6H=%llu BC7=%llu",
          (unsigned long long)live[0], (unsigned long long)live[1], (unsigned long long)live[2],
          (unsigned long long)live[3], (unsigned long long)live[4], (unsigned long long)live[5], (unsigned long long)live[6]);
    VKLOG("BC cache peak requirement bytes: BC1=%llu BC2=%llu BC3=%llu BC4=%llu BC5=%llu BC6H=%llu BC7=%llu",
          (unsigned long long)peak[0], (unsigned long long)peak[1], (unsigned long long)peak[2],
          (unsigned long long)peak[3], (unsigned long long)peak[4], (unsigned long long)peak[5], (unsigned long long)peak[6]);
}
static VkDeviceSize img_class_size(int c) { return (c & 1 ? 6144ull : 4096ull) << (c >> 1); }   // 4K, 6K, 8K, 12K, 16K, 24K, ... 2M
VkDeviceMemory vk_image_memory(const VkMemoryRequirements *req, uint32_t type, VkDeviceSize *off, void **sub) {
    *off = 0; *sub = NULL;
    int c = 0; while (c < IMG_CLASSES && img_class_size(c) < req->size) c++;
    if (c == IMG_CLASSES || req->size > IMG_SLOT_MAX || req->alignment > 4096) {   // memory of its own
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req->size, type}; VkDeviceMemory m;
        return vkAllocateMemory(V.dev, &ai, NULL, &m) ? VK_NULL_HANDLE : m;
    }
    // VkBindImageMemory requires an offset divisible by this image's
    // VkMemoryRequirements::alignment. The original 6144-byte class is
    // not divisible by 4096: its second slot could be bound illegally.
    // Blocks of the same size class but different strides may not share
    // offsets, even if their memory type matches.
    VkDeviceSize stride = vk_img_aligned_stride(img_class_size(c), req->alignment);
    pthread_mutex_lock(&g_imgblk_mu);
    imgblk *b = g_imgblk[c];
    while (b && (b->type != type || b->stride != stride || !b->nfree)) b = b->next;
    if (!b) {
        b = calloc(1, sizeof *b); b->type = type; b->cls = (uint32_t)c; b->stride = stride;
        VkDeviceSize bs = stride * 64;
        if (bs < (2 << 20)) bs = 2 << 20;
        if (bs > IMG_BLOCK) bs = IMG_BLOCK;
        b->nslot = (uint32_t)(bs / stride);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, (VkDeviceSize)b->nslot * stride, type};
        if (vkAllocateMemory(V.dev, &ai, NULL, &b->m)) { pthread_mutex_unlock(&g_imgblk_mu); free(b); return VK_NULL_HANDLE; }
        for (uint32_t i = 0; i < b->nslot; i++) b->bits[i >> 6] |= 1ull << (i & 63);
        b->nfree = b->nslot; b->next = g_imgblk[c]; g_imgblk[c] = b;
    }
    uint32_t i = 0; while (!b->bits[i >> 6]) i += 64; i += (uint32_t)__builtin_ctzll(b->bits[i >> 6]);
    b->bits[i >> 6] &= ~(1ull << (i & 63)); b->nfree--;
    pthread_mutex_unlock(&g_imgblk_mu);
    imgsub *s = malloc(sizeof *s); s->b = b; s->slot = i; *sub = s; *off = (VkDeviceSize)i * b->stride;
    return b->m;
}
static void img_sub_free(imgsub *s) {   // the slot is free again; blocks are kept (the next images of the class take them)
    pthread_mutex_lock(&g_imgblk_mu); s->b->bits[s->slot >> 6] |= 1ull << (s->slot & 63); s->b->nfree++; pthread_mutex_unlock(&g_imgblk_mu); free(s);
}
void vk_rs_variant_retire(vk_rs_variant *v) { if (v) df_add(5, v, NULL); }
void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m) { df_add(0, (void *)b, (void *)m); }
void vk_defer_free_image_sub(VkImage i, void *sub) { df_add(4, (void *)i, sub); }
void img_sub_free_(void *s) { img_sub_free((imgsub *)s); }
void vk_defer_free_image(VkImage i, VkDeviceMemory m) { df_add(1, (void *)i, (void *)m); }
void vk_defer_free_view(VkImageView v) { df_add(2, (void *)v, NULL); }
void vk_defer_free_bview(VkBufferView v) { df_add(3, (void *)v, NULL); }
void vk_defer_free_pipeline(VkPipeline p) { if (p) df_add(7, (void *)p, NULL); }
// Descriptor pools: the allocator counts what each set takes and moves to a new pool before any count runs out. Adreno's driver does not refuse an
// allocation past a pool's sizes: it succeeds and the submission then fails as a whole at vkEndCommandBuffer (VK_ERROR_OUT_OF_HOST_MEMORY; NEO's
// handheld frames with 32-slot texture arrays crossed the old 8192 combined-sampler limit at about the 712th draw)
enum { DP_SETS = 4096 };
static const uint32_t DP_CAP[9] = {[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC] = 16384, [VK_DESCRIPTOR_TYPE_SAMPLER] = 1024, [VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER] = 65536, [VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE] = 1024,
    [VK_DESCRIPTOR_TYPE_STORAGE_IMAGE] = 2048, [VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER] = 4096, [VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER] = 2048,
    [VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] = 32768, [VK_DESCRIPTOR_TYPE_STORAGE_BUFFER] = 4096};
static nvn_hmap g_dsl_need = {.klen = sizeof(VkDescriptorSetLayout)}; static pthread_mutex_t g_dsl_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_dsl_revision = 1;   // published under g_dsl_mu after a real count change
void vk_dsl_register(VkDescriptorSetLayout l, const VkDescriptorSetLayoutBinding *b, uint32_t n) {   // what one set of this layout takes, by type
    uint32_t counts[9] = {0};
    for (uint32_t i = 0; i < n; i++) if ((uint32_t)b[i].descriptorType < 9) counts[b[i].descriptorType] += b[i].descriptorCount;
    pthread_mutex_lock(&g_dsl_mu);
    const uint32_t *previous = nvn_hm_get(&g_dsl_need, &l);
    if (previous && !memcmp(previous, counts, sizeof counts)) { pthread_mutex_unlock(&g_dsl_mu); return; }
    uint32_t *need = malloc(sizeof counts);
    if (!need) die("[vk] descriptor layout counts allocation failed");
    memcpy(need, counts, sizeof counts);
    uint32_t *old = nvn_hm_put(&g_dsl_need, &l, need);
    __atomic_add_fetch(&g_dsl_revision, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_dsl_mu);
    free(old);
}
// Cache counts by value, never a pointer into the replaceable registry.
// A hit has the same snapshot semantics as a locked read at the revision load.
// Unknown layouts retain the old zero-count behavior but are not cached.
static void vk_dsl_counts(VkDescriptorSetLayout l, uint32_t counts[9]) {
    enum { DSL_MEMO = 32 };
    static _Thread_local struct { uint64_t revision; VkDescriptorSetLayout layout; uint32_t counts[9]; } memo[DSL_MEMO];
    uint64_t key = (uint64_t)(uintptr_t)l;
    unsigned k = (unsigned)(((key ^ (key >> 7)) * 0x9E3779B97F4A7C15ull) >> 59);
    uint64_t revision = __atomic_load_n(&g_dsl_revision, __ATOMIC_ACQUIRE);
    if (memo[k].revision == revision && memo[k].layout == l) { memcpy(counts, memo[k].counts, sizeof memo[k].counts); return; }
    pthread_mutex_lock(&g_dsl_mu);
    const uint32_t *registered = nvn_hm_get(&g_dsl_need, &l);
    if (registered) {
        memcpy(counts, registered, sizeof memo[k].counts);
        memcpy(memo[k].counts, registered, sizeof memo[k].counts);
        memo[k].layout = l;
        memo[k].revision = __atomic_load_n(&g_dsl_revision, __ATOMIC_RELAXED);
    } else memset(counts, 0, sizeof memo[k].counts);
    pthread_mutex_unlock(&g_dsl_mu);
}
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l) {
    vksub_t *s = cur();
    uint32_t counts[9]; vk_dsl_counts(l, counts);
    // A request that cannot fit an empty pool must not grow an endless
    // chain of identical pools. The caller requires a valid set.
    for (int t=0;t<9;t++)
        if (counts[t]>DP_CAP[t]) die("[vk] descriptor layout exceeds pool capacity: type %d count %u capacity %u",t,counts[t],DP_CAP[t]);
    for (;;) {
        int fresh=s->dp_cur==s->ndp;
        if (fresh) {
            VkDescriptorPoolSize sz[9]; uint32_t nz = 0;
            for (int t = 0; t < 9; t++) if (DP_CAP[t]) sz[nz++] = (VkDescriptorPoolSize){(VkDescriptorType)t, DP_CAP[t]};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, DP_SETS, nz, sz};
            if (s->ndp == s->capdp) {
                if (s->capdp>INT_MAX/2) die("[vk] descriptor pool count overflow");
                int cap=s->capdp?2*s->capdp:4;
                if ((size_t)cap>SIZE_MAX/sizeof *s->dp) die("[vk] descriptor pool metadata overflow");
                VkDescriptorPool *next=realloc(s->dp,(size_t)cap*sizeof *next);
                if (!next) die("[vk] descriptor pool metadata allocation failed");
                s->dp=next;s->capdp=cap;
            }
            VKCHK(vkCreateDescriptorPool(V.dev, &pi, NULL, &s->dp[s->ndp]));
            s->ndp++;
        }
        if (s->dp_cur != s->dp_counted) { memset(s->dp_used, 0, sizeof s->dp_used); s->dp_sets = 0; s->dp_counted = s->dp_cur; }
        int fits = s->dp_sets < DP_SETS;
        for (int t = 0; t < 9 && fits; t++) if (s->dp_used[t]>DP_CAP[t] || counts[t]>DP_CAP[t]-s->dp_used[t]) fits = 0;
        if (!fits) { s->dp_cur++; continue; }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, s->dp[s->dp_cur], 1, &l};
        VkDescriptorSet set; VkResult r = vkAllocateDescriptorSets(V.dev, &ai, &set);
        if (r == VK_SUCCESS) { s->dp_sets++; for (int t = 0; t < 9; t++) s->dp_used[t] += counts[t]; return set; }
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) die("[vk] vkAllocateDescriptorSets: %d", r);
        if (fresh) die("[vk] vkAllocateDescriptorSets rejected a fresh pool: %d",r);
        s->dp_cur++;
    }
}

// ---------------- submissions: begin, CPU-visible effects, commit ----------------
#include "gfx_vk_read_bridge.inc"
#include "gfx_vk_minimal_back.inc"

static void post(post_op o) {
    vksub_t *s=cur();
    if (s->npost==s->cappost) {
        if (s->cappost>INT_MAX/2) die("[vk] post-operation count overflow");
        int cap=s->cappost?2*s->cappost:64;
        if ((size_t)cap>SIZE_MAX/sizeof *s->post) die("[vk] post-operation size overflow");
        post_op *next=realloc(s->post,(size_t)cap*sizeof *next);
        if (!next) die("[vk] post-operation allocation failed");
        s->post=next;s->cappost=cap;
    }
    s->post[s->npost++]=o;
}
void mtl_init(void) { vk_init(); }
static void pools_readback_barrier(VkCommandBuffer cb, int copied_pools) {
    if (!copied_pools) return;
    // The last part can be dropped after earlier ones were sent; each part must publish its writes for the CPU merge.
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}
static void begin_segment(int continuing) {
    vk_init();
    int capture = vk_pass_dump_user_active();
    uint64_t lock_start = capture ? mem_diag_ns() : 0;
    pthread_mutex_lock(&g_sub_lock);
    uint64_t recycle_start = capture ? mem_diag_ns() : 0;
    uint64_t lock_ns = recycle_start - lock_start;
    if (lock_ns >= 25000000ull)
        vk_diag_summary("[perf] REPLAY_SUB_LOCK source=%llu wait_ns=%llu",(unsigned long long)vk_replay_current_source(),(unsigned long long)lock_ns);
    // the next slot of the ring (g_cur is -1 between submissions, so it cannot say where the ring is: every submission took slot 0 and waited in slot_recycle
    // for the one before to finish on the GPU, which kept the replay of a frame from overlapping the GPU work of the last)
    static int next; int slot = next; next = (next + 1) % NSLOT; vksub_t *s = &g_slot[slot];
    uint64_t wait_end = 0;
    if (vk_replay_failure() || !slot_recycle(s, capture ? &wait_end : NULL)) {
        pthread_mutex_unlock(&g_sub_lock);
        return;
    }
    if (capture) {
        uint64_t recycle_end = mem_diag_ns();
        uint64_t recycle_ns = recycle_end - recycle_start;
        if (recycle_ns >= 50000000ull)
            vk_diag_summary("[perf] REPLAY_SLOT_STALL slot=%d fence=%llu total=%.2f source=%llu wait_ns=%llu reset_ns=%llu wait_path=%s",
                slot, (unsigned long long)s->fence, recycle_ns/1e6,
                (unsigned long long)vk_replay_current_source(),
                (unsigned long long)(wait_end - recycle_start),
                (unsigned long long)(recycle_end - wait_end),
                slot_requires_retirement(s) ? "retirement" : "timeline");
    }
    // Do not publish a recycled slot (or its future fence) until the old
    // submission and command-buffer/descriptor reset have completed.
    pthread_mutex_lock(&g_df_mu);
    vk_retire_begin(&g_df, g_fence + 1);
    g_cur = slot;
    pthread_mutex_unlock(&g_df_mu);
    tile_slots[slot].count=tile_slots[slot].bytes=0;
    s->npost = 0; s->up_used = 0; s->ngw = 0;
    { const char *e = getenv("DM_VK_POOL_READBACK_RANGES"); s->readback_ranges = e && atoi(e); }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    s->main = s->mains[0]; s->nmain_used = 1; s->cb_err = 0; s->up = s->ups[0]; s->nup_used = 1; s->nmain_sent = 0;
    s->budget_group_count=0;s->budget_invalid=0;
    VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++;
    budget_main_begin(s);
    // copied pools: what the game wrote before submitting goes into the GPU copy before any part of the submission can reach the GPU (DM_VK_CB_DRAWS sends
    // parts early; synced at the commit, those parts read the copy as the last submission left it), and only once no earlier submission still reads it
    pthread_rwlock_rdlock(&g_pool_mu); int shadow = g_nshadow_pool != 0; pthread_rwlock_unlock(&g_pool_mu);
    s->copied_pools = shadow;
    if (shadow) {
        int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
        // The previous submission's GPU work, copied pools and guest
        // writes must be visible. Its timing reads and command resets
        // do not access these pool bytes; the selected slot has already
        // passed its separate full retirement wait above.
        if (!mtl_wait_guest(g_fence, ~0ull)) {
            replay_fail("Copied pool guest completion wait", VK_ERROR_UNKNOWN);
            g_cur = -1;
            pthread_mutex_unlock(&g_sub_lock);
            return;
        }
        if (diag) mem_diag_note(0, t, 0);
        if (!vk_pools_sync(NULL)) {
            replay_fail("Copied pool baseline", VK_ERROR_OUT_OF_HOST_MEMORY);
            g_cur = -1;
            pthread_mutex_unlock(&g_sub_lock);
            return;
        }
    }   // (after the completion thread's copy-back of the last submission, not only its GPU work)
    if (g_tsq) { vkCmdResetQueryPool(s->main, g_tsq, 2 * (uint32_t)g_cur, 2); vkCmdWriteTimestamp(s->main, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_tsq, 2 * (uint32_t)g_cur); }
    if (g_cq) vkCmdResetQueryPool(s->main, g_cq, (uint32_t)g_cur * CQ, CQ);
    s->ncq = 0;
    g_npass[g_cur] = 0; if (pass_times_on()) vkCmdResetQueryPool(s->main, g_pq, (uint32_t)(g_cur * PASSQ * 2), PASSQ * 2);
    if (continuing) vk_exec_resume(); else vk_exec_reset();
}
#ifdef __ANDROID__
#include <strings.h>
#include "gfx_vk_submit_uniforms.inc"
#endif
void mtl_sub_begin(void) { begin_segment(0); }
void vk_sub_resume(void) { begin_segment(1); }
void mtl_sub_event(volatile uint32_t *val, uint32_t mode, uint32_t v) {
#ifdef __ANDROID__
    su_write((uintptr_t)val,4);
#endif
    post((post_op){1, val, mode, v, 0, 0, -1}); }
void mtl_sub_counter(uint64_t addr, uint32_t type) {
#ifdef __ANDROID__
    su_write(addr,16);
#endif
    vksub_t *s = cur(); int q = -1;
    if (g_cq && (type == 0 || type == 0x10) && s->ncq < CQ) { q = g_cur * CQ + s->ncq++; vkCmdWriteTimestamp(vk_cmd(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_cq, (uint32_t)q); }
    post((post_op){2, NULL, 0, 0, addr, type, q});
}
static VkMemoryBarrier2 full_barrier(void) {
    return (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                              VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
}
void vk_img_barrier_all(VkCommandBuffer cb) {
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}
void vk_gpu_wrote(uint64_t a, uint64_t n);
void mtl_sub_copy(uint64_t src, uint64_t dst, uint64_t n) {
    VkBuffer sb, db; VkDeviceSize so, dof;
    if (!n) return;
    if (!vk_buf_at(src, n, &sb, &so) || !vk_buf_at(dst, n, &db, &dof)) { VKRED_ONCE(1, "buffer copy outside the memory pools (%#llx → %#llx, %llu bytes)", (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n); return; }
    vk_end_pass_land();
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    VkBufferCopy r = {so, dof, n}; vkCmdCopyBuffer(cb, sb, db, 1, &r);
    vk_img_barrier_all(cb); vk_gpu_wrote(dst, n);
}
void mtl_sub_fill(uint64_t dst, uint64_t n, uint32_t value) {
    VkBuffer db; VkDeviceSize dof;
    if (!n) return;
    if (!vk_buf_at(dst, n, &db, &dof)) { VKRED_ONCE(2, "buffer fill outside the memory pools"); return; }
    vk_end_pass_land();
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    vkCmdFillBuffer(cb, db, dof, n & ~3ull, value);
    vk_img_barrier_all(cb); vk_gpu_wrote(dst, n);
}
// an inline uniform update (UpdateUniformBuffer): the bytes are taken at record time, copied in GPU order from scratch memory
// Inline uniform updates (UpdateUniformBuffer) are deferred instead of ending the render pass (as nvn_mtl.m's ubd_*): a copy cannot run inside a pass, and
// ending it stores every attachment and loads it again in the next pass, which on a tiler is a round trip of the whole tile memory per update (Unity updates
// before nearly every draw: NEO had about 145 passes for 148 draws a frame). NVN applies the update in command order, so a draw after it whose uniform
// binding overlaps it reads a shadow: memory with the deferred updates applied in order (vk_ubd_shadow). The real copies are made in order when a pass
// ends anyway, and at the end of the submission (vk_ubd_land), so later passes, copies, dispatches and the CPU see them as before.
typedef struct { uint64_t lo, hi; VkBuffer sb; VkDeviceSize so; const uint8_t *p; uint8_t *own; } ubd_t;   // p: the bytes for CPU readers (own, or the scratch copy); own: their heap copy, freed with the entry
enum { UBD_MAX = 512 };
static ubd_t g_ubd[UBD_MAX]; static int g_nubd; extern int g_ubd_heap; uint64_t g_ubd_gen = 1, g_ubd_landed, g_ubd_shadows, g_ubd_bytes, g_ns_submit, g_ubd_superseded;
static vk_ubd_changes g_ubd_changes;
int vk_ubd_range_unchanged(uint64_t prior,uint64_t a,uint64_t n) {
    return vk_ubd_changes_disjoint(&g_ubd_changes,prior,g_ubd_gen,a,n);
}
void vk_end_pass_land(void);
void vk_sub_update(uint64_t dst, const void *data, uint64_t n) {
#ifdef __ANDROID__
    su_write(dst,n);
#endif
    VkBuffer db, sb; VkDeviceSize dof, so;
    if (!n) return;
    if (!vk_buf_at(dst, n, &db, &dof)) { VKRED_ONCE(3, "uniform update outside the memory pools"); return; }
    // an update of exactly the range of a deferred one supersedes it: the older one goes (Unity rewrites the same few constant buffers before every draw,
    // so the list keeps about one entry per buffer region, which keeps the landing to a few copies and the shadows cheap to build)
    // Only the pending CPU-side heap copy may be recycled. Scratch already
    // referenced by recorded draws is immutable until submission retirement.
    uint8_t *own = NULL;
    for (int i = g_nubd - 1; i >= 0; i--) if (g_ubd[i].lo == dst && g_ubd[i].hi == dst + n) { own = g_ubd[i].own; memmove(&g_ubd[i], &g_ubd[i + 1], sizeof *g_ubd * (size_t)(g_nubd - i - 1)); g_nubd--; g_ubd_superseded++; break; }
    if (g_nubd == UBD_MAX) vk_end_pass_land();   // too many distinct ranges: they land now
    uint8_t *p = vk_scratch(n, 4, &sb, &so); memcpy(p, data, n);
    // The shadows read the update's bytes again (vk_ubd_read), and the scratch copy is the wrong place to read them from: it is mapped GPU memory, host-visible and
    // coherent but on Adreno not cached (write-combined), where a read costs many times a write. Breath of the Wild rewrites the same 64 bytes of a block about 460
    // times a frame and builds about 280 shadows from them: the memcpy calls that read those bytes back were 17 to 33% of a Galaxy S25 Ultra's replay thread
    // (DM_VK_PROF: 12-27% for the in-flight list, 5-6% for this one), against 3-4% for the 18 MB a frame of bindings copied out of pool memory. An update of up
    // to 4 KB keeps a copy in ordinary memory for them, freed with its entry; a larger one is read from scratch as before (its second copy would cost more than its
    // few reads). Switched within one run, standing in that game's woods (4,850 draws, Turnip 26.2.3): descriptor sets 7.0 -> 4.7 ms a frame, the replay 12.8 ->
    // 11.3 ms, vk_ubd_read 25-39% -> 6% of the samples. DM_VK_UBD_HEAP=0 (live): none, as before
    if (g_ubd_heap && n <= 4096) { if (!own) own = malloc(n); }
    else { free(own); own = NULL; }
    if (own) memcpy(own, data, n);
    g_ubd[g_nubd++] = (ubd_t){dst, dst + n, sb, so, own ? own : p, own}; g_ubd_gen++;
    vk_ubd_change_record(&g_ubd_changes,g_ubd_gen,dst,n);
}
// the draw bisection (gfx_vk_exec.c draw_allowed): the outcome of this submission
extern int g_bis_on, g_bis_lo, g_bis_hi, g_bis_trace, g_bis_var; void vk_bisect_reset_count(void);
static void vk_bisect_result(int ok) {
    static int done, draws_seen; extern uint32_t g_sub_ops[64]; int nd = (int)(g_sub_ops[25] + g_sub_ops[26]);
    if (done) {   // the found draw: one change per submission, then the draw is no longer traced
        if (g_bis_trace >= 0) {
            static const char *what[] = {"as recorded", "depth bias values 0", "no depth bias", "dummy textures", "vertex offset 0", "zero vertex buffer", "in a new pass", "skipped alone (the rest drawn)", "without their fragment shader", "with zero uniform buffers", "with their quad draws skipped", "with all but their quad draws skipped"};
            VKLOG("bisection: draws from %d on %s: %s", g_bis_trace, what[g_bis_var], ok ? "ACCEPTED" : "refused");
            if (++g_bis_var > 11) { g_bis_trace = -1; g_bis_var = 0; }
        }
        vk_bisect_reset_count(); return; }
    if (!g_bis_on) { if (!ok) { g_bis_on = 1; g_bis_lo = 0; g_bis_hi = nd + 1; draws_seen = nd; VKLOG("bisecting the refused submission's %d draws", nd); } vk_bisect_reset_count(); return; }
    int mid = (g_bis_lo + g_bis_hi) / 2;
    if (ok) g_bis_lo = mid; else g_bis_hi = mid;
    if (g_bis_hi - g_bis_lo <= 1) { done = 1; g_bis_on = 0; g_bis_trace = g_bis_lo; VKLOG("bisection: draw %d of %d is the first the driver refuses (traced in the next submission)", g_bis_lo, draws_seen); }
    vk_bisect_reset_count();
}
void vk_ubd_land_drop(void) { for (int i = 0; i < g_nubd; i++) free(g_ubd[i].own); g_nubd = 0; g_ubd_gen++; }
// Landed updates still in flight: their copies are queued but the GPU may not have run them, so memory may not hold them yet; a shadow built on the
// CPU (vk_ubd_read) applies them over memory until their submission completes. Without this a shadow mixed the newest update with the frame before's
// memory (shadows detached from moving characters, far pedestrians flickering).
typedef struct { uint64_t lo, hi, fence; const uint8_t *data; uint8_t *own; } ubd_infl_t;   // data: the update's bytes: its heap copy (own, freed when the entry goes), or its submission's scratch memory, which is not reused before that submission completes
static ubd_infl_t *g_infl; static int g_ninfl, g_capinfl;
// If metadata growth fails, keep recording the GPU copies. A conservative
// range/fence forces CPU preflight to finish them before decoding guest data.
static uint64_t g_infl_racy_lo, g_infl_racy_hi, g_infl_racy_fence;
static int infl_racy_overlaps(uint64_t a, uint64_t n, uint64_t done) {
    return n && n <= UINT64_MAX - a && g_infl_racy_fence > done &&
           a < g_infl_racy_hi && g_infl_racy_lo < a + n;
}

static void infl_prune(void) {
    if (!g_ninfl) return;
    // CPU-only overlay metadata and its heap copies are no longer needed
    // once the completed bytes are visible to the guest. GPU scratch and
    // command resources retain their independent full-retirement fence.
    uint64_t done = guest_memory_done();
    // Fence order survives supersession and append. Only the retired prefix
    // owns heap copies to free; leave the live suffix untouched if none retired.
    int retired = 0;
    while (retired < g_ninfl && g_infl[retired].fence <= done)
        free(g_infl[retired++].own);
    if (!retired) return;
    g_ninfl -= retired;
    if (g_ninfl) memmove(g_infl, g_infl + retired, sizeof *g_infl * (size_t)g_ninfl);
}
static void sub_gpu_wrote(uint64_t a, uint64_t n);
extern int g_x_inflkeep;
void vk_ubd_land(VkCommandBuffer cb) {   // outside a render pass
    if (!g_nubd) return;
    // Resolve each copy once. Guest containment alone is insufficient:
    // nested pools can select different physical backing for subranges.
    VkBuffer dst[sizeof g_ubd / sizeof *g_ubd];
    VkDeviceSize offset[sizeof g_ubd / sizeof *g_ubd];
    for (int i = 0; i < g_nubd; ++i) {
        dst[i] = 0; offset[i] = 0;
        if (!vk_buf_at(g_ubd[i].lo, g_ubd[i].hi - g_ubd[i].lo, &dst[i], &offset[i])) dst[i] = 0;
    }
    // Only deferred writes are eligible: earlier draws retain immutable
    // scratch. Bound look-ahead and keep the order of every surviving copy.
    int kept = 0;
    for (int i = 0; i < g_nubd; ++i) {
        int covered = 0;
        for (int j = i + 1; dst[i] && j < g_nubd && j - i <= 8; ++j) {
            if (dst[i] == dst[j] && g_ubd[j].lo <= g_ubd[i].lo &&
                g_ubd[i].hi <= g_ubd[j].hi && offset[i] >= offset[j] &&
                offset[i] - offset[j] == g_ubd[i].lo - g_ubd[j].lo) {
                covered = 1;
                break;
            }
        }
        if (covered) free(g_ubd[i].own);
        else {
            if (kept != i) { g_ubd[kept] = g_ubd[i]; dst[kept] = dst[i]; offset[kept] = offset[i]; }
            ++kept;
        }
    }
    g_nubd = kept;
    infl_prune();
    for (int i = 0; i < g_nubd; i++) {
        // (the bytes used to be copied into the heap here: a malloc, memcpy and free of up to 64 KB per update, for bytes the scratch memory keeps anyway)
        // An in-flight update of exactly this range goes: this one is applied after it and covers all of it, and completes no earlier, so no reader sees the older
        // one again (at most one such entry, as every landing does this). Breath of the Wild lands the same ranges of one 64 KB block at each pass's end, about 55
        // updates a frame, and they stayed listed until their submissions completed: vk_ubd_read copied every one of them over each shadow it built, 27% of a
        // Galaxy S25 Ultra's replay thread in that loop's memcpy calls and 12% with this (DM_VK_PROF; before vk_sub_update's heap copies, which took most of the
        // rest: switched within one run the replay was 12.9 ms with this and 13.1 without). DM_VK_UBD_KEEP=1 (live): all kept, as before
        for (int k = g_x_inflkeep ? -1 : g_ninfl - 1; k >= 0; k--) if (g_infl[k].lo == g_ubd[i].lo && g_infl[k].hi == g_ubd[i].hi) { free(g_infl[k].own); memmove(&g_infl[k], &g_infl[k + 1], sizeof *g_infl * (size_t)(g_ninfl - k - 1)); g_ninfl--; break; }
        // Replacing an existing range needs no extra slot. Grow only after
        // supersession, and preserve the old allocation on refusal.
        uint64_t fence = g_fence + 1;
        if (g_ninfl == g_capinfl && g_infl_racy_fence != fence &&
            g_capinfl <= INT_MAX / 2) {
            int cap = g_capinfl ? 2 * g_capinfl : 256;
            if ((size_t)cap <= SIZE_MAX / sizeof *g_infl) {
                ubd_infl_t *next = realloc(g_infl, sizeof *g_infl * (size_t)cap);
                if (next) {
                    g_infl = next;
                    g_capinfl = cap;
                }
            }
        }
        if (g_ninfl == g_capinfl) {
            uint64_t lo = g_ubd[i].lo, hi = g_ubd[i].hi;
            if (g_infl_racy_fence <= vk_fence_done()) {
                g_infl_racy_lo = lo;
                g_infl_racy_hi = hi;
            } else {
                if (lo < g_infl_racy_lo) g_infl_racy_lo = lo;
                if (hi > g_infl_racy_hi) g_infl_racy_hi = hi;
            }
            g_infl_racy_fence = fence;
            free(g_ubd[i].own);
            VKRED_ONCE(199, "landed uniform metadata unavailable; using completion waits before CPU reads");
            continue;
        }
        assert(!g_ninfl || g_infl[g_ninfl - 1].fence <= fence);
        g_infl[g_ninfl++] = (ubd_infl_t){g_ubd[i].lo, g_ubd[i].hi, fence, g_ubd[i].p, g_ubd[i].own};
    }
    vk_img_barrier_all(cb);
    // Batch consecutive copies from the same scratch buffer into the same
    // destination. An interval hull conservatively excludes any overlapping
    // destination regions without a quadratic search or reordering.
    for (int i = 0; i < g_nubd;) {
        if (!dst[i]) { ++i; continue; }
        enum { COPY_BATCH = 16 };
        VkBufferCopy r[COPY_BATCH] = {{g_ubd[i].so, offset[i], g_ubd[i].hi - g_ubd[i].lo}};
        VkDeviceSize low = r[0].dstOffset, high = low;
        unsigned count = 1;
        if (g_ubd[i].sb != dst[i] && r[0].size && r[0].size <= UINT64_MAX - low) {
            high += r[0].size;
            while (count < COPY_BATCH && i + (int)count < g_nubd) {
                int j = i + (int)count;
                if (g_ubd[j].sb != g_ubd[i].sb || dst[j] != dst[i]) break;
                VkDeviceSize n = g_ubd[j].hi - g_ubd[j].lo, at = offset[j];
                if (!n || n > UINT64_MAX - at) break;
                VkDeviceSize end = at + n;
                if (at < high && end > low) break;
                r[count++] = (VkBufferCopy){g_ubd[j].so, at, n};
                if (at < low) low = at;
                if (end > high) high = end;
            }
        }
        vkCmdCopyBuffer(cb, g_ubd[i].sb, dst[i], count, r);
        for (unsigned k = 0; k < count; ++k, ++i)
            sub_gpu_wrote(g_ubd[i].lo, g_ubd[i].hi - g_ubd[i].lo);
    }
    vk_img_barrier_all(cb);
    g_ubd_landed += (uint64_t)g_nubd; g_nubd = 0; g_ubd_gen++;
}
int vk_ubd_has_pending(void) { return g_nubd != 0; }
int vk_ubd_overlaps(uint64_t a, uint64_t n) {
    if (!n || !g_nubd) return 0;
    // A malformed wrapping span cannot prove disjointness from pending writes.
    if (n > UINT64_MAX - a) return 1;
    for (int i = 0; i < g_nubd; i++) if (g_ubd[i].lo < a + n && a < g_ubd[i].hi) return 1;
    return 0;
}
// GPU writes to pool memory (buffer copies and fills, texture → buffer copies, storage buffers of dispatches) whose submission may not have completed:
// until it has, a CPU read of that memory (vk_ubd_read: a shadow, a handle in a uniform buffer) may see the bytes from before them or after them
typedef struct { uint64_t lo, hi, fence; } gpuw_t;
static gpuw_t *g_gw; static size_t g_ngw, g_cgw; uint64_t g_ubd_racy;
int g_vk_cpu_ready = 1;   // refreshed by replay at each submission (DM_VK_CPU_READY)
static void sub_gpu_wrote(uint64_t a, uint64_t n) {   // into the open submission's list (pools_copy_back)
    if (g_cur < 0 || !n) return;
    vksub_t *s = &g_slot[g_cur];
    // Completion never walks these ranges for a submission without copied
    // pools. The separate GPU write history still tracks CPU dependencies.
    if (!s->copied_pools) return;
    uint64_t lo = a, hi = a + n, bd = ~0ull; int best = -1;
    if (s->readback_ranges) {
        // Certified writes need not publish untouched gaps. Compact every
        // overlapping or touching range before considering the bounded hull.
        for (int k=s->ngw; k-- > 0;) {
            if (s->gw[k].lo<=hi && lo<=s->gw[k].hi) {
                if (s->gw[k].lo<lo) lo=s->gw[k].lo;
                if (s->gw[k].hi>hi) hi=s->gw[k].hi;
                s->gw[k]=s->gw[--s->ngw];
            }
        }
        if (s->ngw<GW_SUB) {
            s->gw[s->ngw].lo=lo; s->gw[s->ngw++].hi=hi;
            return;
        }
    }
    for (int k = 0; k < s->ngw; k++) { uint64_t d = lo > s->gw[k].hi ? lo - s->gw[k].hi : s->gw[k].lo > hi ? s->gw[k].lo - hi : 0; if (d < bd) { bd = d; best = k; } }
    if (best >= 0 && (bd <= 65536 || s->ngw == GW_SUB)) { if (lo < s->gw[best].lo) s->gw[best].lo = lo; if (hi > s->gw[best].hi) s->gw[best].hi = hi; }
    else { s->gw[s->ngw].lo = lo; s->gw[s->ngw].hi = hi; s->ngw++; }
}
void vk_gpu_wrote(uint64_t a, uint64_t n) {
#ifdef __ANDROID__
    su_write(a,n);
#endif
    if (!n || a > UINT64_MAX - n) return;
    uint64_t f = g_fence + 1;
    // Same-fence ranges are pairwise disjoint and non-touching on entry.
    // Every member connected by this write intersects or touches its
    // original span. Remove all such members, not just the first match.
    // Swapping with the tail is safe: both records have the same fence,
    // and the tail has already been inspected in this reverse scan.
    uint64_t lo = a, hi = a + n, end = hi;
    // Replay frequently revisits the same storage ranges. Hints hold an
    // index, never a pointer or an ownership certificate. Validate against
    // the live entry so swaps, compaction and fence changes are safe misses.
    static size_t hint[256];
    unsigned hk=(unsigned)(((a>>6) ^ (a>>14) ^ (n>>2))&255u);
    size_t idx=hint[hk];
    if (idx && idx<=g_ngw) {
        const gpuw_t *w=&g_gw[idx-1];
        if (w->fence==f && w->lo<=a && hi<=w->hi) return;
    }
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence == f;) {
        gpuw_t w = g_gw[i];
        if (w.lo <= a && hi <= w.hi) { hint[hk]=i+1; return; } // already fully tracked
        if (w.lo <= hi && a <= w.hi) {
            if (w.lo < lo) lo = w.lo;
            if (w.hi > end) end = w.hi;
            g_gw[i] = g_gw[--g_ngw];
        }
    }
    // At capacity, or at a new fence after a large history, reclaim a
    // retired prefix. Amortize proactive moves by requiring a majority
    // retired; the capacity path must reclaim even a single record.
    if (g_ngw == g_cgw || (g_ngw >= 512 && g_gw[g_ngw-1].fence != f)) {
        // This history protects CPU readers, not Vulkan resource reuse.
        uint64_t done = guest_memory_done();
        if (g_ngw && g_gw[0].fence <= done &&
            (g_ngw == g_cgw || g_gw[g_ngw/2].fence <= done)) {
            size_t first = 0, last = g_ngw;
            while (first < last) {
                size_t mid = first + (last-first)/2;
                if (g_gw[mid].fence <= done) first = mid + 1;
                else last = mid;
            }
            g_ngw -= first;
            if (g_ngw) memmove(g_gw,g_gw+first,g_ngw*sizeof *g_gw);
            // Large transient bursts should not retain their high-water
            // allocation forever. Leave at least half the new capacity free.
            if (g_cgw >= 4096 && g_ngw <= g_cgw/8) {
                size_t capacity = 512;
                while (capacity < 2*g_ngw+2) capacity *= 2;
                gpuw_t *next = realloc(g_gw,capacity*sizeof *next);
                if (next) { g_gw = next; g_cgw = capacity; }
            }
        }
    }
    // nxnative gw_add: never evict live writes. The old bounded diagnostic
    // history was allowed to forget a dependency; a readiness check cannot.
    if (g_ngw == g_cgw) {
        if (g_cgw > SIZE_MAX / 2 / sizeof *g_gw) die("[vk] GPU write tracking size overflow");
        size_t capacity = g_cgw ? g_cgw * 2 : 512;
        gpuw_t *next = realloc(g_gw, capacity * sizeof *next);
        if (!next) die("[vk] cannot track live GPU buffer writes");
        g_gw = next; g_cgw = capacity;
    }
    g_gw[g_ngw++] = (gpuw_t){lo, end, f};
    hint[hk]=g_ngw;
    sub_gpu_wrote(a, n);
}
int vk_gpu_pending(uint64_t a, uint64_t n) {
    if (!n) return 0;
    // A wrapping range cannot be certified as safe to read on the CPU.
    if (n > UINT64_MAX - a) return 1;
    if (pool_cpu_view_racy(a, n)) return 1;
    if (!g_ngw && !g_infl_racy_fence) return 0;
    uint64_t done = guest_memory_done();
    if (infl_racy_overlaps(a, n, done)) return 1;
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) if (g_gw[i].lo < a + n && a < g_gw[i].hi) return 1;
    return 0;
}
// Raw tile snapshots cannot apply pending inline writes like vk_ubd_read.
// Leave overlapping copies on the ordered GPU path until their fences retire.
int vk_tile_cpu_readable(uint64_t a, uint64_t n) {
    if (!a || !n || n > UINT64_MAX-a || vk_ubd_overlaps(a,n) || vk_gpu_pending(a,n)) return 0;
    if (g_ninfl) {
        uint64_t done = guest_memory_done();
        for (int i = g_ninfl - 1; i >= 0 && g_infl[i].fence > done; --i)
            if (g_infl[i].lo < a+n && a < g_infl[i].hi) return 0;
    }
    return 1;
}
// Replay owns the write history; completion only advances the visibility watermark.
int vk_cpu_has_pending_writes(void) {
    if (!g_ngw && !g_infl_racy_fence) return 0;
    uint64_t done = guest_memory_done();
    return g_infl_racy_fence > done || (g_ngw && g_gw[g_ngw-1].fence > done);
}
extern int nvn_host_readable(uint64_t addr, uint64_t size);
int vk_rc_operand(uint64_t a, uint64_t *v) {
    if (!a || a > UINT64_MAX - 8) return 0;
    uint8_t bytes[8]; unsigned known = 0;
    // Deferred updates are newer than landed GPU buffer writes. Take the
    // newest deferred byte, without reading pending guest memory at all.
    for (int i = g_nubd - 1; i >= 0 && known != 255; --i) {
        if (g_ubd[i].lo >= a + 8 || g_ubd[i].hi <= a) continue;
        // A complete newest update needs no byte-wise reconstruction.
        // If a newer partial update supplied bytes, preserve their priority.
        if (!known && g_ubd[i].lo <= a && g_ubd[i].hi >= a + 8) {
            memcpy(bytes, g_ubd[i].p + (a - g_ubd[i].lo), 8);
            known = 255;
            break;
        }
        for (unsigned j = 0; j < 8; ++j)
            if (!(known & (1u << j)) && a + j >= g_ubd[i].lo && a + j < g_ubd[i].hi) {
                bytes[j] = g_ubd[i].p[a + j - g_ubd[i].lo]; known |= 1u << j;
            }
    }
    if (known != 255) {
        // In-flight inline copies do not carry ordering relative to every
        // other GPU producer. Leave such operands unknown rather than wait.
        if (vk_gpu_pending(a, 8)) return 0;
        if (g_ninfl) {
            uint64_t done = guest_memory_done();
            // Landed writes are in nondecreasing fence order. Retired
            // entries cannot veto a read, so stop at the live suffix boundary.
            for (int i = g_ninfl - 1; i >= 0 && g_infl[i].fence > done; --i)
                if (g_infl[i].lo < a + 8 && a < g_infl[i].hi) return 0;
        }
        if (!nvn_host_readable(a, 8)) return 0;
        uint8_t base[8]; memcpy(base, (const void *)(uintptr_t)a, 8);
        for (unsigned j = 0; j < 8; ++j) if (!(known & (1u << j))) bytes[j] = base[j];
    }
    memcpy(v, bytes, 8);
    return 1;
}
static int cpu_wait_writer(uint64_t fence) {
    int cut = fence > g_fence;
    if (cut) fence = mtl_sub_commit();
    if (!mtl_wait_guest(fence, UINT64_MAX)) {
        replay_fail("CPU-visible GPU write wait", VK_ERROR_UNKNOWN);
        return 0;
    }
    if (cut) vk_sub_resume();
    return 1;
}

// Port of nxnative 26c898e4e / 1f01e28c cpu_access_ready and gw_wait_prior.
// Called only by replay, before this command allocates descriptors or scratch.
// Target inline updates are already visible through vk_ubd_read. Any updates
// still deferred are later than all tracked GPU writes (GPU producers land
// them first), so they are the donor's later cpu_known ranges. Fills and
// already-landed updates conservatively retain the GPU wait on this backend.
void vk_cpu_ready(uint64_t a, uint64_t n) {
    if (!g_vk_cpu_ready || !n || a > UINT64_MAX - n || (!g_ngw && !g_infl_racy_fence) || pool_cpu_view_racy(a, n)) return;
    uint64_t done = guest_memory_done();
    if (infl_racy_overlaps(a, n, done)) {
        if (!cpu_wait_writer(g_infl_racy_fence)) return;
        done = guest_memory_done();
    }
    if (!g_ngw || g_gw[g_ngw-1].fence <= done) return;
    // Deferred updates are newer than every recorded GPU writer. A recent
    // whole-read cover avoids scanning the live write history altogether.
    // Do this only AFTER the mandatory failed-inline-metadata readiness wait.
    for (int j = g_nubd; j > 0 && g_nubd-j < 8;) {
        const ubd_t *k = &g_ubd[--j];
        if (k->lo <= a && a+n <= k->hi) return;
    }
    // Appends and compaction preserve fence order. Only the live suffix matters;
    // waiting for its newest uncovered overlap also completes every older one.
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) {
        const gpuw_t *w = &g_gw[i];
        if (w->lo >= a + n || a >= w->hi) continue;
        uint64_t at = a > w->lo ? a : w->lo;
        uint64_t end = a + n < w->hi ? a + n : w->hi;
        while (at < end) {
            uint64_t covered = at;
            for (int j = 0; j < g_nubd; j++) {
                const ubd_t *k = &g_ubd[j];
                if (at >= k->lo && at < k->hi && k->hi > covered) covered = k->hi;
            }
            if (covered == at) break;
            at = covered < end ? covered : end;
        }
        if (at == end) continue;   // deferred bytes cover prior and open producers alike
        cpu_wait_writer(w->fence);
        return;
    }
}

// CPU-decoded texture handles occupy the low four bytes of each eight-byte
// slot. Scan the live writer history once, ignoring padding-only overlaps.
void vk_cpu_ready_words(uint64_t a, uint32_t count) {
    if (!g_vk_cpu_ready || !count || (!g_ngw && !g_infl_racy_fence)) return;
    uint64_t n = 8ull * (count - 1) + 4;
    if (a > UINT64_MAX - n) return;
    if (count == 1 || count > 384 || pool_cpu_view_racy(a,n)) {
        vk_cpu_ready(a,n);
        return;
    }
    uint64_t done = guest_memory_done();
    if (infl_racy_overlaps(a,n,done)) {
        vk_cpu_ready(a,n);
        return;
    }
    if (!g_ngw || g_gw[g_ngw-1].fence <= done) return;
    for (int j = g_nubd; j > 0 && g_nubd-j < 8;) {
        const ubd_t *k = &g_ubd[--j];
        if (k->lo <= a && a+n <= k->hi) return;
    }
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) {
        const gpuw_t *w = &g_gw[i];
        if (w->lo >= a+n || a >= w->hi) continue;
        uint64_t lo = w->lo > a ? w->lo-a : 0;
        uint64_t hi = w->hi < a+n ? w->hi-a : n;
        uint64_t slot = lo / 8;
        if (lo % 8 >= 4) ++slot;
        for (; slot < count && slot*8 < hi; ++slot) {
            uint64_t at = a + (lo > slot*8 ? lo : slot*8);
            uint64_t end = a + (hi < slot*8+4 ? hi : slot*8+4);
            while (at < end) {
                uint64_t covered = at;
                for (int j = 0; j < g_nubd; j++) {
                    const ubd_t *k = &g_ubd[j];
                    if (at >= k->lo && at < k->hi && k->hi > covered) covered = k->hi;
                }
                if (covered == at) break;
                at = covered < end ? covered : end;
            }
            if (at == end) continue;
            cpu_wait_writer(w->fence);
            return;
        }
    }
}
// what a GPU read of [a, a + n) sees at this point of the command stream, into dst (memory, then the deferred updates in order)
static void ubd_read_pending(uint64_t a, uint64_t n, uint8_t *dst, int pending) {
    if (vk_gpu_pending(a, n)) { static int k; g_ubd_racy++; if (k < 20) { k++; int cov = 0; for (int i = 0; i < pending; i++) if (g_ubd[i].lo <= a && a + n <= g_ubd[i].hi) cov = 1;
        VKLOG("[RED] a CPU read of %#llx +%llu (%s) overlaps a GPU write not known to be complete", (unsigned long long)a, (unsigned long long)n, cov ? "covered by a deferred update" : "partly from memory"); } }
    // Start at the newest deferred write that covers the whole requested
    // interval. It supersedes base memory and every earlier overlay, but
    // later partial updates must still be applied in command order.
    // Remember the newest intersection while looking for a cover. The
    // forward overlay pass need not revisit a proven disjoint suffix.
    int first = 0, last_pending = 0;
    for (int i = pending; i-- > 0;) {
        if (g_ubd[i].lo >= a+n || a >= g_ubd[i].hi) continue;
        if (!last_pending) last_pending = i + 1;
        if (g_ubd[i].lo <= a && n <= g_ubd[i].hi - a) {
            memcpy(dst, g_ubd[i].p + (a - g_ubd[i].lo), n);
            first = i + 1;
            break;
        }
    }
    // Snapshot completion before reading guest bytes: a fence completing
    // during memcpy must not suppress an overlay on stale pre-completion data.
    uint64_t done = !first && g_ninfl ? guest_memory_done() : 0;
    int infl_first = 0;
    if (!first) {
        // A pending covering landed write supersedes guest bytes and all
        // earlier overlays. Probe only the newest eight live entries: the
        // fallback still reads guest memory and applies the ordered suffix.
        int last = g_ninfl - 1, cover = -1;
        for (int i = last; i >= 0 && last - i < 8 && g_infl[i].fence > done; --i) {
            if (g_infl[i].lo <= a && a <= g_infl[i].hi && n <= g_infl[i].hi - a) {
                cover = i;
                break;
            }
        }
        if (cover >= 0) {
            memcpy(dst, g_infl[cover].data + (a - g_infl[cover].lo), n);
            infl_first = cover + 1;
        } else {
            memcpy(dst, (const void *)(uintptr_t)a, n);
            // Landed entries are appended in nondecreasing fence order;
            // pruning and superseding preserve that order. Skip the retired
            // prefix using the same pre-copy completion snapshot.
            if (last >= 0 && g_infl[0].fence <= done) {
                if (g_infl[last].fence <= done) infl_first = g_ninfl;
                else {
                    int lo = 0, hi = last;
                    while (lo < hi) {
                        int mid = lo + (hi - lo) / 2;
                        if (g_infl[mid].fence <= done) lo = mid + 1;
                        else hi = mid;
                    }
                    infl_first = lo;
                }
            }
        }
    }
    if (!first && g_ninfl) {
        for (int i = infl_first; i < g_ninfl; i++) { if (g_infl[i].fence <= done) continue; uint64_t lo = g_infl[i].lo > a ? g_infl[i].lo : a, hi = g_infl[i].hi < a + n ? g_infl[i].hi : a + n;
            if (lo < hi) memcpy(dst + (lo - a), g_infl[i].data + (lo - g_infl[i].lo), hi - lo); } }
    for (int i = first; i < last_pending; i++) { uint64_t lo = g_ubd[i].lo > a ? g_ubd[i].lo : a, hi = g_ubd[i].hi < a + n ? g_ubd[i].hi : a + n;
        if (lo < hi) memcpy(dst + (lo - a), g_ubd[i].p + (lo - g_ubd[i].lo), hi - lo); }
}
void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst) {
    ubd_read_pending(a, n, dst, g_nubd);
}
// The last intersecting pending update determines whether a read can use
// that update's immutable scratch range directly, without an overlay copy.
static int vk_ubd_newest_overlap(uint64_t a, uint64_t n) {
    if (!n || n > UINT64_MAX-a) return -1;
    for (int i=g_nubd; i-- > 0;)
        if (g_ubd[i].lo < a+n && a < g_ubd[i].hi) return i;
    return -1;
}
// a uniform binding [a, a + n) that deferred updates overlap: its shadow (0 when none overlaps). Shadows are kept per (address, size) until the next update.
int vk_ubd_shadow(uint64_t a, uint64_t n, VkBuffer *buf, VkDeviceSize *off) {
    if (!g_nubd) return 0;
    // Reuse exact-range results within one revision. Across revisions only
    // negative or immutable direct-scratch results can survive a proven
    // disjoint update; a landing/drop leaves a missing revision.
    // Page-aligned rings previously mapped every same-size range to
    // one slot. Mix the page number too, and keep two candidates so a
    // negative probe cannot evict the only hot materialized binding.
    enum { NC = 128 };
    static struct { uint64_t a, n, gen; VkBuffer b; VkDeviceSize o; int overlaps, immutable; } c[NC];
    uint64_t key=(a>>4) ^ (n*UINT64_C(0x9e3779b97f4a7c15));
    unsigned k=(unsigned)((key*UINT64_C(0xd6e8feb86659fd93))>>58)*2;
    if (c[k].a!=a || c[k].n!=n) {
        if ((c[k+1].a==a && c[k+1].n==n) || c[k].gen>c[k+1].gen ||
            (c[k].gen==c[k+1].gen && c[k].overlaps && !c[k+1].overlaps)) ++k;
    }
    extern int g_x_noshc;
    if (!g_x_noshc && c[k].a == a && c[k].n == n &&
        (c[k].gen == g_ubd_gen ||
         ((!c[k].overlaps || c[k].immutable) &&
          vk_ubd_changes_disjoint(&g_ubd_changes,c[k].gen,g_ubd_gen,a,n)))) {
        c[k].gen=g_ubd_gen;
        if (!c[k].overlaps) return 0;
        *buf = c[k].b; *off = c[k].o; return 1;
    }
    int latest = vk_ubd_newest_overlap(a, n);
    if (latest < 0) {
        c[k].a = a; c[k].n = n; c[k].gen = g_ubd_gen; c[k].overlaps = 0; c[k].immutable=0;
        return 0;
    }
    const ubd_t *u = &g_ubd[latest];
    VkDeviceSize al = V.props.limits.minUniformBufferOffsetAlignment;
    // A covering latest write supersedes every older byte, including
    // in-flight updates. Scratch has uniform-buffer usage and remains
    // immutable until its owning submission retires. Never reuse a partial
    // or unaligned binding, and retain the explicit shadow-cache A/B bypass.
    if (!g_x_noshc && u->sb && a >= u->lo && n <= u->hi-a &&
        a-u->lo <= UINT64_MAX-u->so && al && (u->so+(a-u->lo))%al == 0) {
        *buf = u->sb; *off = u->so+(a-u->lo);
        c[k].immutable=1;
    } else {
        // A materialized shadow includes mutable guest memory; never
        // extend its lifetime across an unrelated update.
        c[k].immutable=0;
        uint8_t *d = vk_scratch(n, V.props.limits.minUniformBufferOffsetAlignment, buf, off);
        // The overlap lookup already proved that all later entries are disjoint.
        ubd_read_pending(a, n, d, latest + 1); g_ubd_bytes += n; g_ubd_shadows++;
    }
    c[k].a = a; c[k].n = n; c[k].gen = g_ubd_gen; c[k].b = *buf; c[k].o = *off; c[k].overlaps = 1;
    return 1;
}
void mtl_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }

// completion: a queue of committed submissions, each with its CPU-visible effects
enum { CPEND_INLINE_POST = 64 };
typedef struct cpend { uint64_t fence, frame, source_ticket; int source_timing_valid;
    uint64_t frame_ns; int frame_timed, frame_timing_deferred;
    unsigned budget_mains,budget_uploads,budget_group_count; vk_replay_span budget_groups[MAIN_CBS]; post_op *ops; int n; int slot, rslot; int copied_pools; int ncq; int npass; pass_meta pmeta[PASSQ]; struct cpend *next;
    post_op inline_ops[CPEND_INLINE_POST];
} cpend;
// Normal slot reuse waits for the completion worker, not just GPU retirement.
// Preserve the experimental GPU-only path: if a previous CPU completion is
// still pending, use an independent record instead of overwriting it or waiting.
static cpend g_completion_slots[NSLOT];
static _Atomic int g_completion_busy[NSLOT];
static cpend *completion_record_acquire(int slot,const post_op *ops,int n) {
    if (slot<0 || slot>=NSLOT || n<0 || (size_t)n>SIZE_MAX/sizeof(post_op))
        die("[vk] invalid completion record size or slot");
    cpend *c;
    if (!atomic_exchange_explicit(&g_completion_busy[slot],1,memory_order_acq_rel))
        c=&g_completion_slots[slot];
    else {
        c=malloc(sizeof *c);
        if (!c) die("[vk] completion record allocation failed");
    }
    c->rslot=slot;c->n=n;c->next=NULL;c->ops=NULL;
    if (n) {
        c->ops=n<=CPEND_INLINE_POST ? c->inline_ops : malloc((size_t)n*sizeof *c->ops);
        if (!c->ops) die("[vk] completion post-operation allocation failed");
        memcpy(c->ops,ops,(size_t)n*sizeof *c->ops);
    }
    return c;
}
// Called only after unlink, copyback, counter delivery and command reset.
// The caller must not touch the record again, including its fence.
static void completion_post_ops_release(cpend *c) {
    if (c->ops!=c->inline_ops) free(c->ops);
    c->ops=NULL;c->n=0;
}
static void completion_record_release(cpend *c) {
    completion_post_ops_release(c);
    int slot=c->rslot;
    if (c==&g_completion_slots[slot])
        atomic_store_explicit(&g_completion_busy[slot],0,memory_order_release);
    else free(c);
}
static cpend *g_ch, *g_ct; static pthread_mutex_t g_cmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_ccv = PTHREAD_COND_INITIALIZER;
static cpend *g_rh,*g_rt;
static pthread_cond_t g_rcv=PTHREAD_COND_INITIALIZER;
// A nonempty queue includes its active record. Its single consumer
// will examine the next record without another notification.
static void completion_enqueue(cpend *c) {
    pthread_mutex_lock(&g_cmu);
    int wake=!g_ch;
    if (g_ct) g_ct->next=c; else g_ch=c;
    g_ct=c;
    if(wake)pthread_cond_signal(&g_ccv);
    pthread_mutex_unlock(&g_cmu);
}
// Both queues share the same completion records. Move ownership only
// after guest copyback and post-ops. The second worker retains the
// slot until its workload/pass queries and resets are finished.
static void completion_transfer(cpend *c) {
    pthread_mutex_lock(&g_cmu);
    g_ch=c->next;
    if (!g_ch) g_ct=NULL;
    c->next=NULL;
    int wake=!g_rh;
    if (g_rt) g_rt->next=c; else g_rh=c;
    g_rt=c;
    if(wake)pthread_cond_signal(&g_rcv);
    pthread_mutex_unlock(&g_cmu);
}
uint64_t guest_ns(void);
static uint64_t gpu_ticks(void) { uint64_t g = guest_ns(); if (!g) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); g = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; } return g * 12 / 625; }
// GPU time per NVN frame (the sum of its submissions' timestamp spans), for the timing line's GPU column: the frame a submission belongs to is the one being replayed
static uint64_t g_cur_frame;
static vk_frame_timing g_frame_timing=VK_FRAME_TIMING_INIT;
static vk_replay_work g_replay_work=VK_REPLAY_WORK_INIT;
void vk_replay_work_boundary(uint64_t ticket,int replay) { vk_replay_work_close(&g_replay_work,ticket,replay); }
void vk_replay_work_cpu_boundary(uint64_t ticket,uint64_t cpu_ns,int known,uint64_t active_cpu_ns,int active_known) {
    vk_replay_work_close_cpu(&g_replay_work,ticket,1,cpu_ns,known,active_cpu_ns,active_known);
}
int vk_replay_source_active_cpu_ns(uint64_t ticket,uint64_t *ns) {
    return vk_replay_work_active_cpu_ns(&g_replay_work,ticket,ns);
}
unsigned vk_replay_source_load_us(uint64_t ticket,uint32_t *cpu,uint32_t *gpu) {
    return vk_replay_work_load_us(&g_replay_work,ticket,cpu,gpu);
}
double vk_replay_source_ms(uint64_t ticket) { return vk_replay_work_ms(&g_replay_work,ticket); }
uint64_t vk_replay_current_source(void) { return vk_replay_work_current(&g_replay_work); }
vk_replay_dependency vk_replay_source_dependency(uint64_t ticket) {
    return vk_replay_work_dependency(&g_replay_work, ticket);
}
void mtl_set_frame(uint64_t f) { __atomic_store_n(&g_cur_frame, f, __ATOMIC_RELAXED); }
double mtl_gpu_ms(uint64_t f) { return vk_frame_timing_ms(&g_frame_timing,f); }
double vk_gpu_ms_recent(void) {   // the latest finished frame's GPU time among the last 8 (-1: none known)
    uint64_t f = __atomic_load_n(&g_cur_frame, __ATOMIC_RELAXED);
    for (uint64_t k = 2; k < 8 && k <= f; k++) { double g = mtl_gpu_ms(f - k); if (g >= 0) return g; }
    return -1;
}
// DM_VK_PASS_SPIKE=<ms> (with DM_VK_PASS_TIMES, default 25). Completion
// thread only: group by actual replay source ticket, not guest frame counter.
// Individual timestamp spans can overlap; their sum is not exclusive GPU time.
static uint64_t g_sf_source, g_sf_guest_first, g_sf_guest_last;
static struct { double ms; pass_meta m; } g_sf[6];
static unsigned g_nsf, g_sf_passes, g_sf_submits, g_sf_untimed, g_sf_limit;
static double g_sf_tot;
static void pass_spike_add(double ms, const pass_meta *m) {
    g_sf_tot += ms; g_sf_passes++;
    unsigned i=0;
    while(i<g_nsf && g_sf[i].ms>=ms) i++;
    if(i>=6) return;
    if(g_nsf<6) g_nsf++;
    for(unsigned j=g_nsf-1;j>i;j--) g_sf[j]=g_sf[j-1];
    g_sf[i].ms=ms; g_sf[i].m=*m;
}
static void pass_spike_flush(void) {
    static double lim = -1; if (lim < 0) { const char *e = getenv("DM_VK_PASS_SPIKE"); lim = e && atof(e) > 0 ? atof(e) : 25; }
    double fg = g_sf_source ? vk_replay_source_ms(g_sf_source) : -1;
    if (g_sf_source && (g_sf_tot > lim || fg > lim)) {
        char b[1200]; int o = snprintf(b, sizeof b,
            "GPU_SOURCE_SPIKE source=%llu guest_first=%llu guest_last=%llu replay_ms=%.2f timed_sum_ms=%.2f timed_passes=%u submissions=%u untimed_submits=%u query_limit_submits=%u:",
            (unsigned long long)g_sf_source,(unsigned long long)g_sf_guest_first,(unsigned long long)g_sf_guest_last,
            fg,g_sf_tot,g_sf_passes,g_sf_submits,g_sf_untimed,g_sf_limit);
        for (unsigned i = 0; i < g_nsf && o < (int)sizeof b - 100; i++) { const pass_meta *m = &g_sf[i].m;
            if (m->fmt == PT_DISPATCH) o += snprintf(b + o, sizeof b - (size_t)o, " #%u %.2f ms (dispatch %ux%ux%u);", m->fidx, g_sf[i].ms, m->w, m->h, m->draws);
            else o += snprintf(b + o, sizeof b - (size_t)o, " #%u %.2f ms (%ux%u fmt %u, %u draws);", m->fidx, g_sf[i].ms, m->w, m->h, m->fmt, m->draws & 0xffff); }
        VKLOG("%s", b);
    }
    g_nsf = g_sf_passes = g_sf_submits = g_sf_untimed = g_sf_limit = 0; g_sf_tot = 0;
}
static int budget_read_retired(const cpend *c,uint64_t *ns) {
    if(!g_budget_q||!c->source_timing_valid||c->slot<0||
        !c->budget_mains||c->budget_mains>MAIN_CBS||c->budget_uploads>MAIN_CBS||
        !c->budget_group_count||c->budget_group_count>MAIN_CBS)return 0;
    uint64_t stamp[BUDGET_QUERIES]={0};
    uint32_t base=(uint32_t)c->slot*BUDGET_QUERIES;
    unsigned n=2*c->budget_mains;
    if(vkGetQueryPoolResults(V.dev,g_budget_q,base,n,n*sizeof stamp[0],stamp,sizeof stamp[0],
        VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS)return 0;
    n=c->budget_uploads;
    if(n&&vkGetQueryPoolResults(V.dev,g_budget_q,base+2*MAIN_CBS,n,n*sizeof stamp[0],stamp+2*MAIN_CBS,
        sizeof stamp[0],VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS)return 0;
    return vk_replay_spans_ns(stamp,BUDGET_QUERIES,c->budget_groups,c->budget_group_count,
        V.timestamp_bits,V.props.limits.timestampPeriod,ns);
}
typedef struct { uint64_t ticks, ready; } counter_query_result;
// The slot has retired on the GPU but is still CPU-owned until g_done.
// Read the exact recorded query prefix once; unavailable timestamp values
// are undefined, even when another query in the same batch is available.
static int counter_read_retired(const cpend *c, int end_valid, counter_query_result rows[CQ]) {
    if (!end_valid || !g_cq || c->slot < 0 || c->ncq <= 0 || c->ncq > CQ) return 0;
    uint32_t count = (uint32_t)c->ncq;
    memset(rows, 0, count * sizeof rows[0]);
    VkResult result = vkGetQueryPoolResults(V.dev, g_cq, (uint32_t)c->slot * CQ,
        count, count * sizeof rows[0], rows, sizeof rows[0],
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    return result == VK_SUCCESS || result == VK_NOT_READY;
}
static int counter_retired_age(const cpend *c, int q, uint64_t tend, int end_valid,
        const counter_query_result rows[CQ], int have_batch,uint64_t *age) {
    if (q < 0 || !end_valid || !g_cq || c->slot < 0 || c->ncq <= 0 || c->ncq > CQ) return 0;
    uint32_t base = (uint32_t)c->slot * CQ;
    if ((uint32_t)q < base || (uint32_t)q - base >= (uint32_t)c->ncq) return 0;
    unsigned i = (uint32_t)q - base;
    uint64_t tq = 0;
    if (have_batch) {
        if (!rows[i].ready) return 0;
        tq = rows[i].ticks;
    } else if (vkGetQueryPoolResults(V.dev, g_cq, (uint32_t)q, 1, sizeof tq,
            &tq, sizeof tq, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return 0;
    return vk_replay_counter_age(tq,tend,V.timestamp_bits,age);
}
static void guest_completion_publish(uint64_t fence) {
    pthread_mutex_lock(&g_done_mu);
    if (fence > g_guest_done) {
        __atomic_store_n(&g_guest_done, fence, __ATOMIC_RELEASE);
        if(g_guest_waiters)pthread_cond_broadcast(&g_guest_done_cv);
    }
    pthread_mutex_unlock(&g_done_mu);
}
static int completion_reset_commands(const cpend *c) {
    if (g_prereset > 0 && c->rslot >= 0) {
        vksub_t *s = &g_slot[c->rslot];
        if (s->fence == c->fence) {
            // The replay cannot reuse this slot until slot readiness advances.
            // Only reset the command buffers used by this submission.
            for (int i = 0; i < s->nmain_used; i++) {
                VkResult result=vkResetCommandBuffer(s->mains[i], 0);
                if (result != VK_SUCCESS) {
                    replay_fail("Vulkan retired main command reset", result);
                    return 0;
                }
            }
            // A dropped submission can clear up_used even if its last
            // upload buffer was begun. Keep that reset on the error path.
            int uploads = s->nup_used - (c->slot >= 0 && !s->up_used);
            for (int i = 0; i < uploads; i++) {
                VkResult result=vkResetCommandBuffer(s->ups[i], 0);
                if (result != VK_SUCCESS) {
                    replay_fail("Vulkan retired upload command reset", result);
                    return 0;
                }
            }
        }
    }
    return 1;
}
static int completion_reset_descriptors(const cpend *c) {
    if (g_prereset > 0 && c->rslot >= 0) {
        vksub_t *s = &g_slot[c->rslot];
        if (s->fence == c->fence) return slot_reset_descriptors(s);
    }
    return 1;
}
// Query storage belongs to the completed slot until full retirement.
static int frame_read_retired(const cpend *c,uint64_t *tend,uint64_t *ns) {
    *tend=*ns=0;
    if (!g_tsq || c->slot<0) return 0;
    uint64_t t[2];
    if (vkGetQueryPoolResults(V.dev,g_tsq,2*(uint32_t)c->slot,2,sizeof t,t,8,VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS)
        return 0;
    *tend=t[1];
    const vk_replay_span span={0,1};
    return vk_replay_spans_ns(t,2,&span,1,V.timestamp_bits,V.props.limits.timestampPeriod,ns)&&*ns>0;
}
// Failure is latched before taking these locks. Checking it under the
// corresponding queue mutex closes the check-to-sleep race. Do not hold
// the completion-watermark lock or either queue lock across another lock.
static void replay_wake_workers(void) {
    pthread_mutex_lock(&g_cmu);
    pthread_cond_broadcast(&g_ccv);
    pthread_cond_broadcast(&g_rcv);
    pthread_mutex_unlock(&g_cmu);
    pthread_mutex_lock(&g_df_mu);
    pthread_cond_broadcast(&g_df_cv);
    pthread_mutex_unlock(&g_df_mu);
}
static void *completion_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "dm-vk-complete"); crash_thread_init();
#ifdef __ANDROID__
    dm_perf_critical_thread(DM_ADPF_WORKER_COMPLETE,1);
#endif
    uint64_t probe_after=0;
    for (;;) {
        pthread_mutex_lock(&g_cmu);
        while (!g_ch && !vk_replay_failure()) pthread_cond_wait(&g_ccv, &g_cmu);
        if (vk_replay_failure()) { pthread_mutex_unlock(&g_cmu); break; }
        cpend *c = g_ch;
        uint64_t tail=g_ct->fence;
        pthread_mutex_unlock(&g_cmu);
        if (vk_replay_failure()) break;
        if (V.has_timeline) {
            if (gpu_execution_probe(c->fence,tail,&probe_after)==VK_ERROR_DEVICE_LOST) {
                replay_fail("GPU timeline counter query",VK_ERROR_DEVICE_LOST);
                break;
            }
            if (!wait_fence(c->fence)) break;
        } else {
            VkResult result = vk_wait_one_fence(
                vkWaitForFences, V.dev, g_fring[c->fence % NFRING], 1);
            if (result != VK_SUCCESS) {
                replay_fail("GPU frame-ring fence wait", result);
                break;
            }
            gpu_execution_publish(c->fence);
        }
#ifdef __ANDROID__
        if (dm_crash_trace_available())
            dm_crash_trace_record(DM_TRACE_REPLAY_COMPLETE, mem_diag_ns(),
                                  c->source_ticket, c->fence, 0);
#endif
        tile_complete(c->rslot);
        if (c->copied_pools) pools_copy_back(&g_slot[c->rslot]);
        // With no guest post-operations, copyback is the last guest
        // dependency. A slow driver timing query must not delay SyncWait
        // or the next copied-pool refresh. The slot still waits for g_done.
        int event_only=1;
        for (int i=0;i<c->n;i++) if (c->ops[i].kind!=1) {event_only=0;break;}
        if (event_only) {
            // Events do not use the GPU clock. Publish in recorded order
            // without waiting for timestamp queries; mixed batches retain
            // their original ordering and counter-clock anchoring.
            for (int i=0;i<c->n;i++) {
                post_op *o=&c->ops[i];
                if (o->mode==1) *o->val+=o->v; else *o->val=o->v;
            }
            guest_completion_publish(c->fence);
        }
        // Event-only submissions have no guest clock consumer. Do not
        // make subsequent guest completions wait for their timing queries.
        // Counter-bearing submissions still use their own immutable pair
        // and the ordered counter clock map before guest publication.
        c->frame_timing_deferred=event_only;
        c->frame_timed=0;c->frame_ns=0;
        if (!event_only) {
            uint64_t tend=0;
            c->frame_timed=frame_read_retired(c,&tend,&c->frame_ns);
            uint64_t now = gpu_ticks();
            // Counter timestamps: one affine map of the GPU clock onto the guest's unit, anchored at the submission's end and at its completion.
            // The guest clock freezes while the game is held (pause menu, background, the system keyboard: guest_clock_freeze_for) and the GPU
            // counter keeps running, so the map is re-anchored when its end leads now. Now leading the map's end by 100 ms also catches a counter
            // wrap (a driver with fewer valid timestamp bits) and slow drift; a report then never lands past the guest clock.
            static uint64_t g_ts_o,g_ts_last; static int g_ts_set; uint64_t ts_end = now,qe=0;
            int end_valid=c->frame_timed;
            if (end_valid) {
                if (V.timestamp_bits<64) tend &= (UINT64_C(1)<<V.timestamp_bits)-1;
                end_valid=vk_replay_nvn_ticks(tend,V.props.limits.timestampPeriod,&qe);
            }
            if (end_valid) {
                // A wrapped endpoint must re-anchor even on a short counter
                // period. Upper invalid bits cannot affect guest time.
                if (!g_ts_set || qe<g_ts_last || g_ts_o + qe > now || now - (g_ts_o + qe) > 1920000ull) { g_ts_o = now - qe; g_ts_set = 1; }
                g_ts_last=qe;
                ts_end = g_ts_o + qe;
            }
            counter_query_result counter_rows[CQ];
            int counter_batch = counter_read_retired(c, end_valid, counter_rows);
            for (int i = 0; i < c->n; i++) {
                post_op *o = &c->ops[i];
                if (o->kind == 1) { if (o->mode == 1) *o->val += o->v; else *o->val = o->v; continue; }
                // The guest measures frame time as the difference of two reports; back-dating each to its own submission's completion compressed
                // that difference (the completion thread drains several submissions in one burst), so Unreal's automatic resolution read 17 ms of a
                // frame that took 33 ms and raised the resolution. A report without a usable query takes the submission's end on the same map.
                uint64_t ts=ts_end,age=0,guest_age=0;
                if (counter_retired_age(c,o->q,tend,end_valid,counter_rows,counter_batch,&age) &&
                    vk_replay_nvn_ticks(age,V.props.limits.timestampPeriod,&guest_age) && guest_age<=ts_end)
                    ts=ts_end-guest_age;
                // render_cond: a timestamp report's counter field is 0, as on the GPU (gfx_vk_exec.c render_cond evaluates conditions on it)
                uint64_t rec[2] = {o->type == 0 || o->type == 0x10 ? (DM_GAME_RENDER_COND ? 0 : ts) : o->type == NVN_COUNTER_TYPE_SAMPLES_PASSED ? (1u << 20) : 0, ts}; memcpy((void *)(uintptr_t)o->addr, rec, sizeof rec);
            }
            // The GPU, copied pool writes and guest-visible post operations are
            // complete. NVN SyncWait need not wait for unrelated timing aggregation
            // or host command-buffer recycling. Slot reuse still requires g_done.
            guest_completion_publish(c->fence);
        }
        // Frame duration aggregation is ordered by the retirement owner.
        // Replay workload timestamps are not guest-visible post-ops.
        // Move them to the retirement owner so a slow query cannot
        // prevent the next record's guest-memory publication.
        // Guest post-op heap storage is CPU-only and no longer consumed.
        completion_post_ops_release(c);
        completion_transfer(c);
        // Do not touch c after transfer; the retirement worker can free it.
        if (vk_replay_failure()) break;
    }
#ifdef __ANDROID__
    dm_perf_critical_thread(DM_ADPF_WORKER_COMPLETE,0);
#endif
    return NULL;
}
static void *completion_retire_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "dm-vk-reset"); crash_thread_init();
#ifdef __ANDROID__
    dm_perf_critical_thread(DM_ADPF_WORKER_RETIRE,1);
#endif
    for (;;) {
        pthread_mutex_lock(&g_cmu);
        while (!g_rh && !vk_replay_failure()) pthread_cond_wait(&g_rcv, &g_cmu);
        if (vk_replay_failure()) { pthread_mutex_unlock(&g_cmu); break; }
        cpend *c=g_rh;
        pthread_mutex_unlock(&g_cmu);
        if (vk_replay_failure()) break;
        if (c->frame_timing_deferred) {
            uint64_t unused_end;
            c->frame_timed=frame_read_retired(c,&unused_end,&c->frame_ns);
        }
        uint64_t replay_ns=0;
        int replay_timed=budget_read_retired(c,&replay_ns);
        int pass_enabled=g_pq && pass_times_on();
        int np=c->npass,untimed=c->slot<0 || np<0 || np>PASSQ;
        uint64_t t[PASSQ*2];
        if(pass_enabled && !untimed && np)
            untimed=vkGetQueryPoolResults(V.dev,g_pq,(uint32_t)(c->slot*PASSQ*2),(uint32_t)np*2,
                sizeof t,t,8,VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS;
        // No query pool or slot-owned resource is touched after the reset.
        // Failure must not make the slot reusable.
        if (!completion_reset_commands(c)) break;
        if (!completion_reset_descriptors(c)) break;
        slot_publish_ready(c->fence);
        // The completion record remains owned by this worker. Its CPU-only
        // aggregates must stay ordered, but need not hold the replay slot.
        if (c->frame_timed) {
            __atomic_fetch_add(&g_gpu_ns,c->frame_ns,__ATOMIC_RELAXED);
            vk_frame_timing_add(&g_frame_timing,c->frame,c->frame_ns);
        }
        vk_replay_work_complete(&g_replay_work,c->source_ticket,replay_ns,replay_timed);
        if (pass_enabled) {
            if (c->source_ticket != g_sf_source) {
                pass_spike_flush(); g_sf_source = c->source_ticket; g_sf_guest_first = c->frame;
            }
            g_sf_guest_last=c->frame; g_sf_submits++;
            if (np >= PASSQ) g_sf_limit++;
            if (!untimed && np) {
                pthread_mutex_lock(&g_pass_stats_mu);
                for (int i = 0; i < np; i++) {
                    const vk_replay_span span={0,1}; uint64_t ns=0;
                    if (!vk_replay_spans_ns(&t[2*i],2,&span,1,V.timestamp_bits,V.props.limits.timestampPeriod,&ns) || !ns) { untimed=1; continue; }
                    double ms=ns/1e6;
                    pass_spike_add(ms,&c->pmeta[i]); int f=(int)c->pmeta[i].fidx;
                    g_pacc[f]+=ms; g_pcnt[f]++; g_plast[f]=c->pmeta[i]; if(f+1>g_pmax)g_pmax=f+1;
                }
                pthread_mutex_unlock(&g_pass_stats_mu);
            }
            g_sf_untimed += !!untimed;
        }
        pthread_mutex_lock(&g_cmu);
        g_rh=c->next;
        if (!g_rh) g_rt=NULL;
        pthread_mutex_unlock(&g_cmu);
        uint64_t retired_fence=c->fence;
        completion_record_release(c);
        pthread_mutex_lock(&g_done_mu);
        if (retired_fence > g_done) {
            __atomic_store_n(&g_done, retired_fence, __ATOMIC_RELEASE);
            if(g_done_waiters)pthread_cond_broadcast(&g_done_cv);
        }
        pthread_mutex_unlock(&g_done_mu);
    }
#ifdef __ANDROID__
    dm_perf_critical_thread(DM_ADPF_WORKER_RETIRE,0);
#endif
    return NULL;
}
static void completion_start(void) {
    // A wall-clock adjustment can otherwise expire a pending replay wait
    // early or extend it. Both the condition and its deadline use uptime.
    if (completion_wait_init()) die("[vk] completion condition initialization");
    pthread_t t;
    if (pthread_create(&t, NULL, completion_retire_main, NULL)) die("[vk] command retirement thread");
    pthread_detach(t);
    if (pthread_create(&t, NULL, completion_main, NULL)) die("[vk] completion thread");
    pthread_detach(t);
    if (pthread_create(&t, NULL, df_main, NULL)) die("[vk] resource retirement thread");
    pthread_detach(t);
}

// DM_VK_MEMLOG=<s>: every s seconds a line with the process's memory (/proc/self/status: resident anonymous / file / shared, swapped), the system's (/proc/meminfo, memory pressure
// from /proc/pressure/memory) and the pools made zero-copy (hardware buffers: never swapped) or copied. Android's low-memory killer ends a game with SIGKILL and nothing in its log;
// sampling from outside (dumpsys meminfo, run-as) stalled for half a minute under that pressure on an AYN Thor (Pokemon Pokopia, 2026-11-02), and these reads do not
static long kb_of(const char *buf, const char *key) { const char *p = strstr(buf, key); return p ? strtol(p + strlen(key), NULL, 10) : -1; }
static int slurp_small(const char *path, char *buf, size_t n) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    size_t k = fread(buf, 1, n - 1, f); fclose(f); buf[k] = 0; return 1;
}
static void *memlog_main(void *arg) {
    unsigned s = (unsigned)(uintptr_t)arg; char st[4096], mi[4096], ps[256];
    for (;;) {
        sleep(s);
        if (!slurp_small("/proc/self/status", st, sizeof st) || !slurp_small("/proc/meminfo", mi, sizeof mi)) continue;
        const char *some = slurp_small("/proc/pressure/memory", ps, sizeof ps) ? strstr(ps, "avg10=") : NULL;
        uint64_t retained; pthread_mutex_lock(&g_zcf_mu); retained = g_zcf_bytes; pthread_mutex_unlock(&g_zcf_mu);
        VKLOG("[mem] process: anon %ld MB, file %ld MB, shared %ld MB, swapped %ld MB | system: available %ld MB, free %ld MB, swap free %ld MB, pressure %.*s | pools cumulative: zero-copy %.0f MB (%.0f MB of it backed when first used, %.0f MB not used yet), copied %.0f MB, used %.0f MB | reuse cache: %.0f MB retained (%.0f MB budget)",
              kb_of(st, "RssAnon:") >> 10, kb_of(st, "RssFile:") >> 10, kb_of(st, "RssShmem:") >> 10, kb_of(st, "VmSwap:") >> 10,
              kb_of(mi, "MemAvailable:") >> 10, kb_of(mi, "MemFree:") >> 10, kb_of(mi, "SwapFree:") >> 10, some ? 11 : 1, some ? some : "?", (g_zc_bytes + g_lazy_bytes) / 1048576.0, g_lazy_bytes / 1048576.0, (g_lazy_total - g_lazy_bytes) / 1048576.0, g_cp_bytes / 1048576.0, g_used_bytes / 1048576.0, retained / 1048576.0, atomic_load_explicit(&g_zcf_budget, memory_order_relaxed) / 1048576.0);
    }
    return NULL;
}
static void memlog_start(void) {
    const char *e = getenv("DM_VK_MEMLOG"); int s = e ? atoi(e) : 0; if (s <= 0) return;
    pthread_t t; if (!pthread_create(&t, NULL, memlog_main, (void *)(uintptr_t)s)) pthread_detach(t);
}
uint64_t mtl_sub_commit(void) {
    if (vk_replay_failure()) {
        if (g_cur >= 0) {
            vk_ubd_land_drop();
            g_cur = -1;
            pthread_mutex_unlock(&g_sub_lock);
        }
        return g_fence + 1;
    }
    { void vk_prof_end(void); vk_prof_end(); }
    vksub_t *s = cur();
    vk_end_pass_land();
    pools_readback_barrier(s->main, s->copied_pools);
    budget_main_end(s);
    if (g_tsq) vkCmdWriteTimestamp(s->main, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_tsq, 2 * (uint32_t)g_cur + 1);
    VkResult er = vkEndCommandBuffer(s->main); if (s->cb_err && er >= 0) er = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (er < 0) tile_slots[g_cur].count=0;
    if (er < 0) {   // the driver refused something recorded in it: logged with what the submission held, then it is dropped and the game goes on
        extern uint32_t g_sub_ops[64]; char ops[600]; int o = 0;
        for (int i = 0; i < 64 && o < (int)sizeof ops - 16; i++) if (g_sub_ops[i]) o += snprintf(ops + o, sizeof ops - (size_t)o, " %d:%u", i, g_sub_ops[i]);
        static int n; if (n++ < 3) VKLOG("[RED] vkEndCommandBuffer failed (%d): submission dropped; record ops (op:count)%s", er, ops);
        vk_bisect_result(0);
        if (s->nmain_sent) {   // parts already sent may still run: nothing more is submitted (the submission below only signals its fence)
            s->nmain_sent = s->nmain_used; s->up_used = 0; s->cb_err = 0; s->no_ts = 1; vk_ubd_land_drop();
        } else {
            VkResult reset = vkResetCommandPool(V.dev, s->pool, 0);
            if (reset != VK_SUCCESS) {
                replay_fail("Vulkan rejected submission pool reset", reset);
                vk_ubd_land_drop();
                g_cur = -1;
                pthread_mutex_unlock(&g_sub_lock);
                return g_fence + 1;
            }
            VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            s->main = s->mains[0]; s->nmain_used = 1; s->cb_err = 0; s->no_ts = 1;   // no timestamps: the slot's queries still hold an older submission's
            if (s->nup_used > 1) { s->up = s->ups[0]; s->nup_used = 1; }
            VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++; s->up_used = 0; vk_ubd_land_drop();
            pools_readback_barrier(s->main, s->copied_pools);
            VKCHK(vkEndCommandBuffer(s->main));
        }
    }
    else vk_bisect_result(1);
    { extern uint32_t g_sub_ops[64]; memset(g_sub_ops, 0, sizeof g_sub_ops); }
    if (s->up_used) { vk_img_barrier_all(s->up); VKCHK(vkEndCommandBuffer(s->up)); }
    uint64_t f = ++g_fence;
    VkCommandBuffer cbs[1 + MAIN_CBS]; uint32_t ncb = 0; if (s->up_used) cbs[ncb++] = s->up; for (int i = s->nmain_sent; i < s->nmain_used; i++) cbs[ncb++] = s->mains[i];
    VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 0, NULL, 1, &f};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 0, NULL, NULL, ncb, cbs, 1, &g_timeline};
    VkFence fe = VK_NULL_HANDLE;
    if (!V.has_timeline) {
        // Slot recycle has already retired the older user of this fence.
        fe = g_fring[f % NFRING];
        VkResult reset = vk_replay_failure();
        if (reset == VK_SUCCESS) reset = vkResetFences(V.dev, 1, &fe);
        if (reset != VK_SUCCESS) {
            replay_fail("GPU frame-ring fence reset", reset);
            g_cur = -1;
            pthread_mutex_unlock(&g_sub_lock);
            return f;
        }
        si.pNext = NULL;
        si.signalSemaphoreCount = 0;
    }
    // Reserve independent CPU completion state before submitting GPU work.
    cpend *c=completion_record_acquire(g_cur,s->post,s->npost);
    uint64_t submit_start=mem_diag_ns();
    pthread_mutex_lock(&g_vk_queue_mu);
    uint64_t submit_lock=mem_diag_ns();
    VkResult r = vk_replay_failure();
    if (r == VK_SUCCESS) r = vkQueueSubmit(V.q, 1, &si, fe);
    uint64_t submit_end=mem_diag_ns();
    vk_submit_timing_add(&g_replay_submit_timing[0],submit_start,submit_lock,submit_end,ncb);
    pthread_mutex_unlock(&g_vk_queue_mu);
    g_ns_submit+=submit_end-submit_start;
    if (submit_end-submit_start>=50000000ull && vk_pass_dump_user_active())
        vk_diag_summary("[perf] REPLAY_SUBMIT_STALL frame=%llu source=%llu fence=%llu lock=%.2f submit=%.2f cbs=%u result=%d",
            (unsigned long long)__atomic_load_n(&g_cur_frame,__ATOMIC_RELAXED),
            (unsigned long long)vk_replay_current_source(),
            (unsigned long long)f,(submit_lock-submit_start)/1e6,(submit_end-submit_lock)/1e6,ncb,r);
    if (r != VK_SUCCESS) {
        replay_fail("Vulkan replay submit", r);
        completion_record_release(c);
        g_cur = -1;
        pthread_mutex_unlock(&g_sub_lock);
        return f;
    }
    void vk_guest_flow_submitted(int accepted, uint64_t fence);
    vk_guest_flow_submitted(er >= 0, f);
    s->fence = f;
    c->fence = f; c->frame = __atomic_load_n(&g_cur_frame, __ATOMIC_RELAXED); c->slot = s->no_ts ? -1 : g_cur; s->no_ts = 0;
    c->copied_pools = s->copied_pools;
    c->ncq = c->slot >= 0 ? s->ncq : 0;
    // The actual present boundary, not the guest's diagnostics counter,
    // closes this batch. All accepted early and final groups share the
    // final retirement fence; dropped or untimed work remains unknown.
    if(er>=0&&ncb)budget_group(s,0);
    c->source_ticket=vk_replay_work_submit_at(&g_replay_work,f);
#ifdef __ANDROID__
    if (dm_crash_trace_available())
        dm_crash_trace_record(DM_TRACE_REPLAY_SUBMIT, submit_end, c->source_ticket, f, ncb);
#endif
    c->source_timing_valid=er>=0&&!s->budget_invalid&&g_budget_q&&s->budget_group_count;
    c->budget_mains=(unsigned)s->nmain_used;
    c->budget_uploads=(unsigned)(s->nup_used-!s->up_used);
    c->budget_group_count=s->budget_group_count;
    memcpy(c->budget_groups,s->budget_groups,c->budget_group_count*sizeof c->budget_groups[0]);
    c->npass = g_npass[g_cur]; memcpy(c->pmeta, g_pmeta[g_cur], sizeof(pass_meta) * (size_t)c->npass);
    completion_enqueue(c);
    s->npost = 0; g_cur = -1;
    pthread_mutex_unlock(&g_sub_lock);
    return f;
}
uint64_t mtl_last_fence(void) { return g_fence; }
int mtl_wait_guest(uint64_t fence, uint64_t timeout_ns) {
    if (__atomic_load_n(&g_guest_done, __ATOMIC_ACQUIRE) >= fence) return 1;
    if (!timeout_ns) return 0;
    if (vk_replay_failure()) return __atomic_load_n(&g_guest_done, __ATOMIC_ACQUIRE) >= fence;
    struct timespec dl; if (clock_gettime(CLOCK_MONOTONIC, &dl)) return 0;
    uint64_t ns = (uint64_t)dl.tv_nsec + (timeout_ns > 3600ull * 1000000000ull ? 3600ull * 1000000000ull : timeout_ns);
    dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull);
    pthread_mutex_lock(&g_done_mu); ++g_guest_waiters;
    while (g_guest_done < fence && !vk_replay_failure()) if (pthread_cond_timedwait(&g_guest_done_cv, &g_done_mu, &dl)) break;
    int ok = g_guest_done >= fence; --g_guest_waiters; pthread_mutex_unlock(&g_done_mu);
    return ok;
}
int mtl_wait(uint64_t fence, uint64_t timeout_ns) {
    // Completion publishes CPU-visible copies before this release/acquire boundary.
    // Already retired fences and nonblocking polls need neither a clock nor a mutex.
    if (__atomic_load_n(&g_done, __ATOMIC_ACQUIRE) >= fence) return 1;
    if (!timeout_ns) return 0;
    if (vk_replay_failure()) return __atomic_load_n(&g_done, __ATOMIC_ACQUIRE) >= fence;
    struct timespec dl; if (clock_gettime(CLOCK_MONOTONIC, &dl)) return 0;
    uint64_t ns = (uint64_t)dl.tv_nsec + (timeout_ns > 3600ull * 1000000000ull ? 3600ull * 1000000000ull : timeout_ns);
    dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull);
    pthread_mutex_lock(&g_done_mu); ++g_done_waiters;
    while (g_done < fence && !vk_replay_failure()) if (pthread_cond_timedwait(&g_done_cv, &g_done_mu, &dl)) break;
    int ok = g_done >= fence; --g_done_waiters; pthread_mutex_unlock(&g_done_mu);
    return ok;
}
void mtl_finish(void) { mtl_wait(g_fence, ~0ull); }
void mtl_drain(void) { mtl_finish(); vk_pipeline_cache_save(); }
