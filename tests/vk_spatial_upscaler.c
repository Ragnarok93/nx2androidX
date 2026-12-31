// Exercise the production spatial recorder with a desktop Vulkan loader.
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "spatial_upscaler.h"
#include "fsr_vert.spv.h"
#include "fsr_easu_frag.spv.h"
#include "fsr_rcas_frag.spv.h"
#include "gsr1_frag.spv.h"
#include "vivid_frag.spv.h"

#define CHECK(call) do { VkResult r = (call); if (r != VK_SUCCESS) { \
    fprintf(stderr, "%s returned %d\n", #call, r); exit(1); } } while (0)
#define VKLOG(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)

typedef struct vk_rs_variant vk_rs_variant;
typedef struct {
    VkImage img;
    VkDeviceMemory mem;
    VkFormat fmt;
    uint32_t w, h, samples, layers, levels, d;
    VkImageAspectFlags aspect;
    VkImageLayout layout;
    VkImageUsageFlags usage;
    VkImageViewType vtype;
    vk_rs_variant *present_backing;
} vkimg_t;

static struct {
    VkPhysicalDevice pd;
    VkDevice dev;
    VkQueue q;
    uint32_t qf;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties mem;
    VkPipelineCache pcache;
    int has_dynrender;
} V;

static VkFormat g_sfmt = VK_FORMAT_R8G8B8A8_UNORM;
pthread_mutex_t g_vk_queue_mu = PTHREAD_MUTEX_INITIALIZER;
static int selected_mode, sharpness = 50, rcas_enabled = 1;
int dm_spatial_mode(void) { return selected_mode; }
int dm_rcas_enabled(void) { return rcas_enabled; }
int dm_rcas_saved_strength(void) { return sharpness; }
int dm_fsr_sharpness(void) { return rcas_enabled ? sharpness : 0; }
int vk_pass_dump_user_active(void) { return 1; }
static void vk_pipeline_cache_changed(void) {}

static uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++) {
        VkMemoryPropertyFlags flags = V.mem.memoryTypes[i].propertyFlags;
        if ((bits & (1u << i)) && (flags & want) == want && !(flags & avoid)) return i;
    }
    return UINT32_MAX;
}

static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT,
        VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, from, to,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
}

static void vk_img_barrier_all(VkCommandBuffer cb) {
    VkAccessFlags access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, access, access};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 1, &b, 0, NULL, 0, NULL);
}

struct vk_rs_variant {
    VkImage image;
    VkImageView view;
    _Atomic unsigned refs;
    VkFormat format;
    VkImageAspectFlags aspect;
    VkImageLayout layout;
    uint32_t logical_w, logical_h, physical_w, physical_h;
};
#include "gfx_vk_reconstruction.h"

static void vk_rs_variant_destroy(vk_rs_variant *v) {
    if (v) {
        unsigned previous = atomic_fetch_sub(&v->refs, 1);
        assert(previous > 1); // each fixture owns its allocation separately
    }
}

static int fail_spatial_allocation;
static VkResult allocate_spatial_memory(VkDevice device, const VkMemoryAllocateInfo *info,
                                        const VkAllocationCallbacks *callbacks, VkDeviceMemory *memory) {
    if (fail_spatial_allocation) {
        fail_spatial_allocation = 0;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    return vkAllocateMemory(device, info, callbacks, memory);
}

static VkFence busy_spatial_fence;
static VKAPI_ATTR VkResult VKAPI_CALL wait_spatial_fence(VkDevice device, uint32_t count,
                                                         const VkFence *fences, VkBool32 all,
                                                         uint64_t timeout) {
    if (!timeout && count == 1 && busy_spatial_fence && fences[0] == busy_spatial_fence)
        return VK_TIMEOUT;
    return vkWaitForFences(device, count, fences, all, timeout);
}

#define SPATIAL_HOST_PROBE 1
#define NATIVE_RCAS_HOST_PROBE 1
#include "gfx_vk_native_present.h"
#define vkAllocateMemory allocate_spatial_memory
#define vkWaitForFences wait_spatial_fence
#include "gfx_vk_spatial.h"
#undef vkWaitForFences
#undef vkAllocateMemory

enum { SRC = 20, OUT = 32 };
static VkCommandPool test_pool;
static VkCommandBuffer test_cb;
static VkBuffer pixels;
static VkDeviceMemory host_memory;
static uint8_t *mapped;

static void setup_buffers(void) {
    VkBufferCreateInfo buf = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, OUT * OUT * 8,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
#ifdef GUEST_ENLARGEMENT_PROBE
        | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
#endif
#if defined(GUEST_ENLARGEMENT_PROBE) || defined(SGSR2_HOST_PROBE)
        | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
#endif
    };
    CHECK(vkCreateBuffer(V.dev, &buf, NULL, &pixels));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev, pixels, &req);
    uint32_t type = vk_mem_type(req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    assert(type != UINT32_MAX);
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type};
    CHECK(vkAllocateMemory(V.dev, &alloc, NULL, &host_memory));
    CHECK(vkBindBufferMemory(V.dev, pixels, host_memory, 0));
    CHECK(vkMapMemory(V.dev, host_memory, 0, VK_WHOLE_SIZE, 0, (void **)&mapped));
    VkCommandPoolCreateInfo pool = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf};
    CHECK(vkCreateCommandPool(V.dev, &pool, NULL, &test_pool));
    VkCommandBufferAllocateInfo cb = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL,
        test_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    CHECK(vkAllocateCommandBuffers(V.dev, &cb, &test_cb));
}

static void begin(void) {
    VkCommandBufferBeginInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(test_cb, &info));
    vk_img_barrier_all(test_cb);
}

static void complete(void) {
    CHECK(vkEndCommandBuffer(test_cb));
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &test_cb};
    CHECK(vkQueueSubmit(V.q, 1, &submit, VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(V.q));
}

static spatial_image source_image(int size) {
    spatial_image saved = g_spatial.image[SP_OUTPUT];
    g_spatial.image[SP_OUTPUT] = (spatial_image){0};
    assert(spatial_image_ready(SP_OUTPUT, size, size,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, g_sfmt));
    spatial_image src = g_spatial.image[SP_OUTPUT];
    g_spatial.image[SP_OUTPUT] = saved;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            uint8_t *p = mapped + (size * y + x) * 4;
            p[0] = (x < 2 || x > size - 3) ? 255 : y < size / 2 ? 55 : 218;
            p[1] = x + y > size - 1 ? 250 : 14;
            p[2] = 76;
            p[3] = 173;
        }
    begin();
    barrier(test_cb, src.texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0}, {size, size, 1}};
    vkCmdCopyBufferToImage(test_cb, pixels, src.texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier(test_cb, src.texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    complete();
    return src;
}

static void readback_pixels(VkImage image, uint32_t w, uint32_t h) {
    begin();
    VkBufferImageCopy region = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(test_cb, image, VK_IMAGE_LAYOUT_GENERAL, pixels, 1, &region);
    vk_img_barrier_all(test_cb);
    complete();
}

static void readback(VkImage image, uint32_t w, uint32_t h) {
    readback_pixels(image, w, h);
    assert(mapped[0] >= 180 && mapped[4 * ((h - 1) * w)] < 95);
    for (uint32_t i = 0; i < w * h; i++)
        assert(abs((int)mapped[i * 4 + 3] - 173) <= 1);
}

static void check_vivid(spatial_image *input) {
    uint8_t unprocessed[OUT * OUT * 4];
    memcpy(unprocessed, mapped, sizeof unprocessed);
    spatial_image target = g_spatial.image[SP_OUTPUT];
    g_spatial.image[SP_OUTPUT] = (spatial_image){0};
    assert(spatial_image_ready(SP_OUTPUT, OUT, OUT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, g_sfmt));
    spatial_image display = g_spatial.image[SP_OUTPUT];
    g_spatial.image[SP_OUTPUT] = target;
    int full[] = {0, 0, OUT, OUT};
    begin();
    barrier(test_cb, display.texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue black = {{0, 0, 0, 1}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(test_cb, display.texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    assert(vivid_record(test_cb, input->texture.img, full, 0,
                        display.texture.img, display.view, 0, 0, OUT, OUT));
    barrier(test_cb, display.texture.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    complete();
    readback(display.texture.img, OUT, OUT);
    assert(memcmp(unprocessed, mapped, sizeof unprocessed));
    spatial_image_drop(&display);
}

static void run_spatial(void) {
    // The separate fixtures use independent synthetic ticket ranges.
    CHECK(vkQueueWaitIdle(V.q));
    spatial_drop_images();
    const char *names[] = {"None", "Bilinear", "FSR 1", "GSR 1", "GSR 2"};
    int mode = SP_NATIVE;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        assert(!strcmp(names[i], spatial_mode_name(mode)));
        mode = spatial_mode_next(mode);
    }
    assert(mode == SP_NATIVE && spatial_mode_restore(SP_LEGACY_AUTO) == SP_SGSR2);
    spatial_image src = source_image(SRC);
    int crop[] = {2, 2, 16, 16};
    uint8_t bilinear[OUT * OUT * 4], fsr[OUT * OUT * 4];
    static uint64_t ticket = 0;
    const int modes[] = {SP_BILINEAR, SP_FSR1, SP_SGSR1, SP_NATIVE};
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        selected_mode = modes[i];
        rcas_enabled = selected_mode != SP_NATIVE;  // legacy selection
        spatial_image *out = spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, ++ticket, NULL);
        if (selected_mode == SP_NATIVE) {
            assert(!out && spatial_active == SP_NATIVE);
            continue;
        }
        assert(out && spatial_active == selected_mode);
        unsigned slot = g_spatial.slot;
        assert(spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, ticket, NULL) == out);
        assert(spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, 0, NULL) == NULL);
        assert(g_spatial.slot == slot);
        readback(out->texture.img, OUT, OUT);
        if (selected_mode == SP_BILINEAR) memcpy(bilinear, mapped, sizeof bilinear);
        else assert(memcmp(bilinear, mapped, sizeof bilinear));
        if (selected_mode == SP_FSR1) memcpy(fsr, mapped, sizeof fsr);
        if (selected_mode == SP_SGSR1) {
            assert(memcmp(fsr, mapped, sizeof fsr));
            check_vivid(out);
        }
    }
    rcas_enabled = 1;
    // Zero sharpness bypasses a native-size picture, even when a previous
    // frame submitted reconstruction.
    sharpness = 0;
    unsigned slot = g_spatial.slot;
    const int filters[] = {SP_BILINEAR, SP_FSR1, SP_SGSR1, SP_SGSR2};
    for (unsigned i = 0; i < sizeof filters / sizeof filters[0]; i++) {
        selected_mode = filters[i];
        assert(!spatial_reconstruct(&src.texture, crop, 1, 16, 16, ++ticket, NULL));
        assert(spatial_requested == selected_mode && spatial_active == SP_NATIVE);
        assert(g_spatial.slot == slot);
        // A bypassed ticket cannot be reconstructed by a later re-entry.
        assert(!spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, ticket, NULL));
        assert(g_spatial.slot == slot);
    }
    selected_mode = SP_FSR1;
    sharpness = 0;
    spatial_image *resized = spatial_reconstruct(&src.texture, crop, 1, 24, OUT, ++ticket, NULL);
    assert(resized && resized->texture.w == 24);
    readback(resized->texture.img, 24, OUT);
    uint8_t easu_only[24 * OUT * 4];
    memcpy(easu_only, mapped, sizeof easu_only);
    sharpness = 50;
    vkDestroyPipeline(V.dev, g_spatial.pipeline[SP_RCAS], NULL);
    g_spatial.pipeline[SP_RCAS] = VK_NULL_HANDLE;
    g_spatial.failed_passes |= 1u << SP_RCAS;
    spatial_image *no_sharpness = spatial_reconstruct(&src.texture, crop, 1, 24, OUT, ++ticket, NULL);
    assert(no_sharpness && spatial_active == SP_FSR1);
    assert(!strcmp(spatial_reason, "output sharpening unavailable"));
    readback(no_sharpness->texture.img, 24, OUT);
    assert(!memcmp(easu_only, mapped, sizeof easu_only));
    g_spatial.failed_passes &= ~(1u << SP_RCAS);

    // The same-size output and source already exist. Only the sharpening
    // intermediate needs a new allocation.
    fail_spatial_allocation = 1;
    no_sharpness = spatial_reconstruct(&src.texture, crop, 1, 24, OUT, ++ticket, NULL);
    assert(!fail_spatial_allocation && no_sharpness && spatial_active == SP_FSR1);
    assert(!strcmp(spatial_reason, "output sharpening unavailable"));
    readback(no_sharpness->texture.img, 24, OUT);
    assert(!memcmp(easu_only, mapped, sizeof easu_only));

    fail_spatial_allocation = 1;
    no_sharpness = spatial_reconstruct(&src.texture, crop, 1, 24, OUT, ++ticket, NULL);
    assert(fail_spatial_allocation && no_sharpness && spatial_active == SP_FSR1);
    assert(!strcmp(spatial_reason, "output sharpening unavailable"));
    fail_spatial_allocation = 0;

    // Read back the preceding FSR frame, then inject contention at its
    // retirement check independently of the driver's scheduling.
    readback(no_sharpness->texture.img, 24, OUT);
    assert(!memcmp(easu_only, mapped, sizeof easu_only));
    // Force the next command slot's zero-timeout check to fail, even
    // though the real Vulkan fixture has drained the queue for readback.
    unsigned cursor=g_spatial.slot;
    unsigned busy_slot=cursor%SP_SLOTS;
    uint64_t old_completion=g_spatial.completion_ticket[busy_slot];
    busy_spatial_fence=g_spatial.fence[busy_slot];
    VkImage preserved=no_sharpness->texture.img;
    assert(busy_spatial_fence);
    assert(!spatial_reconstruct(&src.texture,crop,1,24,OUT,++ticket,NULL));
    assert(spatial_active==SP_NATIVE&&!strcmp(spatial_reason,"reconstruction GPU slot busy"));
    assert(g_spatial.slot==cursor && g_spatial.completion_ticket[busy_slot]==old_completion);
    assert(g_spatial.image[SP_OUTPUT].texture.img==preserved && !g_spatial.submit_failed && !g_spatial.retry_after);
    busy_spatial_fence=VK_NULL_HANDLE;
    no_sharpness=spatial_reconstruct(&src.texture,crop,1,24,OUT,++ticket,NULL);
    assert(no_sharpness&&g_spatial.slot==cursor+1&&spatial_active==SP_FSR1);
    readback(no_sharpness->texture.img,24,OUT);
    selected_mode = SP_SGSR2;
    V.has_dynrender = 0;
    busy_spatial_fence = no_sharpness->last_use;
    VkImage old_output = no_sharpness->texture.img;
    assert(busy_spatial_fence);
    assert(!spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, ++ticket, NULL));
    assert(spatial_active == SP_NATIVE);
    assert(!strcmp(spatial_reason, "previous reconstruction image still in flight"));
    assert(g_spatial.image[SP_OUTPUT].texture.img == old_output);
    assert(!g_spatial.retry_after && !g_spatial.shared_output_retry.after);
    busy_spatial_fence = VK_NULL_HANDLE;
    spatial_image *fallback = spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, ++ticket, NULL);
    assert(fallback && spatial_active == SP_BILINEAR);
    readback(fallback->texture.img, OUT, OUT);
    V.has_dynrender = 1;
    spatial_image_drop(&src);
}

static uint64_t slider_distance(const uint8_t *base, const uint8_t *current, unsigned bytes) {
    uint64_t distance = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        if (i % 4 == 3) assert(base[i] == current[i]);
        else distance += (unsigned)abs((int)base[i] - current[i]);
    }
    return distance;
}

static void check_spatial_slider(void) {
    CHECK(vkQueueWaitIdle(V.q));
    spatial_drop_images();
    spatial_image src = source_image(SRC);
    int crop[] = {2, 2, 16, 16};
    uint8_t unsharpened[OUT * OUT * 4];
    uint64_t ticket = 1000;
    for (int mode = SP_BILINEAR; mode <= SP_SGSR1; ++mode) {
        selected_mode = mode;
        sharpness = 0;
        spatial_image *out = spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, ++ticket, NULL);
        assert(out && spatial_active == mode);
        readback(out->texture.img, OUT, OUT);
        memcpy(unsharpened, mapped, sizeof unsharpened);
        uint64_t previous = 0, quarter = 0;
        for (sharpness = 25; sharpness <= 100; sharpness += 25) {
            out = spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, ++ticket, NULL);
            assert(out && spatial_active == mode);
            readback(out->texture.img, OUT, OUT);
            uint64_t distance = slider_distance(unsharpened, mapped, sizeof unsharpened);
            fprintf(stderr, "slider mode=%d strength=%d distance=%llu\n", mode, sharpness, (unsigned long long)distance);
            // Saturation and quantization can flatten individual steps.
            assert(distance >= previous);
            if (sharpness == 25) quarter = distance;
            previous = distance;
            assert(g_spatial.encoding == (unsigned)mode * 128u + (unsigned)sharpness);
        }
        assert(quarter > 0 && previous > quarter);
        sharpness = 75;
        rcas_enabled = 0;
        out = spatial_reconstruct(&src.texture, crop, 1, OUT, OUT, ++ticket, NULL);
        assert(out && spatial_active == mode && g_spatial.report_sharpness_requested == 75 &&
               g_spatial.report_sharpness_applied == 0);
        readback(out->texture.img, OUT, OUT);
        assert(!memcmp(unsharpened, mapped, sizeof unsharpened));
        rcas_enabled = 1;
    }
    uint8_t native[16 * 16 * 4];
    readback_pixels(src.texture.img, SRC, SRC);
    for (unsigned y = 0; y < 16; y++)
        memcpy(native + y * 16 * 4, mapped + ((17 - y) * SRC + 2) * 4, 16 * 4);
    const int modes[] = {SP_NATIVE, SP_BILINEAR, SP_FSR1, SP_SGSR1, SP_SGSR2};
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        selected_mode = modes[i];
        rcas_enabled = 0;
        sharpness = 75;
        assert(!spatial_reconstruct(&src.texture, crop, 1, 16, 16, ++ticket, NULL));
        rcas_enabled = 1;
        sharpness = 0;
        assert(!spatial_reconstruct(&src.texture, crop, 1, 16, 16, ++ticket, NULL));
        uint64_t last = 0;
        for (sharpness = 25; sharpness <= 100; sharpness += 25) {
            spatial_image *out = spatial_reconstruct(&src.texture, crop, 1, 16, 16, ++ticket, NULL);
            assert(out && out->texture.w == 16 && out->texture.h == 16 &&
                   spatial_active == SP_NATIVE && g_spatial.report_sharpness_applied == sharpness);
            readback(out->texture.img, 16, 16);
            uint64_t distance = slider_distance(native, mapped, sizeof native);
            assert(distance && distance >= last);
            last = distance;
        }
    }
    g_spatial.replay_flags = SP_REPLAY_SHARPENED;
    sharpness = 25;
    assert(!spatial_reconstruct(&src.texture, crop, 1, 16, 16, ++ticket, NULL));
    g_spatial.replay_flags = 0;
    puts("native-size sharpening, exact bypass and replay sharpening guard PASS");
    CHECK(vkQueueWaitIdle(V.q));
    spatial_drop_images();
    spatial_image_drop(&src);
    sharpness = 50;
}

// Exercise the production direct path, not a separate copy of its shader.
// A fixture-owned allocation is borrowed by the same fence-retained lease
// used by Android. Run each variant with a fresh intermediate/cache state.
static void check_native_direct_rcas(void) {
    const VkFormat formats[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM};
    VkFormat saved = g_sfmt;
    uint64_t ticket = 10000;
    const int full[] = {0, 0, SRC, SRC};
    uint8_t input[SRC * SRC * 4], staged[SRC * SRC * 4];
    unsigned comparisons = 0;
    for (unsigned f = 0; f < sizeof formats / sizeof formats[0]; ++f) {
        CHECK(vkQueueWaitIdle(V.q));
        spatial_drop_images();
        g_sfmt = formats[f];
        spatial_image src = source_image(SRC);
        src.texture.usage = src.usage;
        src.texture.vtype = VK_IMAGE_VIEW_TYPE_2D;
        vk_rs_variant backing = {.image=src.texture.img, .refs=1,
            .format=g_sfmt, .aspect=VK_IMAGE_ASPECT_COLOR_BIT, .layout=VK_IMAGE_LAYOUT_GENERAL,
            .logical_w=SRC, .logical_h=SRC, .physical_w=SRC, .physical_h=SRC};
        selected_mode = SP_NATIVE;
        rcas_enabled = 1;
        for (unsigned pattern = 0; pattern < 4; ++pattern) {
            for (unsigned y = 0; y < SRC; ++y)
                for (unsigned x = 0; x < SRC; ++x) {
                    uint8_t *p = input + 4*(y*SRC+x);
                    p[0] = pattern==0 ? 90 : pattern==1 ? (x<2 || y==0 ? 255 : 30) :
                        pattern==2 ? ((x+y)%2 ? 220 : 35) : (uint8_t)(x*13+y*7);
                    p[1] = pattern==0 ? 125 : (uint8_t)(x*17+y*11);
                    p[2] = pattern==0 ? 180 : (uint8_t)(y*19+x*3);
                    p[3] = (uint8_t)(x*23+y*29); // varying alpha, including zero
                }
            memcpy(mapped,input,sizeof input);
            begin();
            barrier(test_cb,src.texture.img,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy region = {0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0},{SRC,SRC,1}};
            vkCmdCopyBufferToImage(test_cb,pixels,src.texture.img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region);
            barrier(test_cb,src.texture.img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL);
            complete();
            for (sharpness=25; sharpness<=100; sharpness+=25) {
                spatial_drop_images();
                src.texture.present_backing=NULL;
                spatial_image *out=spatial_reconstruct(&src.texture,full,0,SRC,SRC,++ticket,NULL);
                assert(out && spatial_active==SP_NATIVE && g_spatial.report_sharpness_applied==sharpness);
                assert(g_spatial.image[SP_INTERMEDIATE].texture.img);
                readback_pixels(out->texture.img,SRC,SRC);
                memcpy(staged,mapped,sizeof staged);
                spatial_drop_images();
                src.texture.present_backing=&backing;
                out=spatial_reconstruct(&src.texture,full,0,SRC,SRC,++ticket,NULL);
                assert(out && spatial_active==SP_NATIVE && g_spatial.report_sharpness_applied==sharpness);
                assert(!g_spatial.image[SP_SOURCE].texture.img && !g_spatial.image[SP_INTERMEDIATE].texture.img);
                assert(backing.view && atomic_load(&backing.refs)==2);
                readback_pixels(out->texture.img,SRC,SRC);
                for (unsigned i=0;i<sizeof staged;++i) {
                    if (i%4==3) assert(mapped[i]==input[i] && staged[i]==input[i]);
                    else assert(abs((int)mapped[i]-(int)staged[i])<=1);
                }
                spatial_collect_sources();
                assert(atomic_load(&backing.refs)==1);
                ++comparisons;
            }
        }
        // The full native source can feed FSR1 and GSR1 without an
        // identity staging transfer. Compare the actual enlarged pixels.
        uint8_t scaled[OUT * OUT * 4];
        const int backends[] = {SP_FSR1, SP_SGSR1};
        for (unsigned m = 0; m < sizeof backends / sizeof backends[0]; ++m) {
            selected_mode = backends[m];
            for (sharpness = 0; sharpness <= 75; sharpness += 75) {
                spatial_drop_images();
                src.texture.present_backing = NULL;
                spatial_image *out = spatial_reconstruct(&src.texture, full, 0, OUT, OUT, ++ticket, NULL);
                assert(out && spatial_active == selected_mode && g_spatial.image[SP_SOURCE].texture.img);
                readback_pixels(out->texture.img, OUT, OUT);
                memcpy(scaled, mapped, sizeof scaled);
                spatial_drop_images();
                src.texture.present_backing = &backing;
                out = spatial_reconstruct(&src.texture, full, 0, OUT, OUT, ++ticket, NULL);
                assert(out && spatial_active == selected_mode && !g_spatial.image[SP_SOURCE].texture.img);
                assert(atomic_load(&backing.refs) == 2);
                readback_pixels(out->texture.img, OUT, OUT);
                for (unsigned i = 0; i < sizeof scaled; ++i)
                    assert(abs((int)mapped[i] - (int)scaled[i]) <= 1);
                spatial_collect_sources();
                assert(atomic_load(&backing.refs) == 1);
            }
        }
        selected_mode = SP_NATIVE;

        // Retaining the lease must not accidentally enable direct sampling
        // for a cropped image or a full image with vertical inversion.
        const int cropped[] = {2, 2, SRC-4, SRC-4};
        sharpness=50;
        for (unsigned flip=0;flip<2;++flip) {
            const int *rect=flip ? full : cropped;
            const unsigned size=(unsigned)rect[2], bytes=size*size*4;
            spatial_drop_images();
            src.texture.present_backing=NULL;
            spatial_image *out=spatial_reconstruct(&src.texture,rect,flip,size,size,++ticket,NULL);
            assert(out && spatial_active==SP_NATIVE && g_spatial.report_sharpness_applied==sharpness);
            readback_pixels(out->texture.img,size,size);
            memcpy(staged,mapped,bytes);
            spatial_drop_images();
            src.texture.present_backing=&backing;
            out=spatial_reconstruct(&src.texture,rect,flip,size,size,++ticket,NULL);
            assert(out && spatial_active==SP_NATIVE && g_spatial.report_sharpness_applied==sharpness);
            assert(g_spatial.image[SP_INTERMEDIATE].texture.img && atomic_load(&backing.refs)==2);
            readback_pixels(out->texture.img,size,size);
            assert(!memcmp(staged,mapped,bytes));
            spatial_collect_sources();
            assert(atomic_load(&backing.refs)==1);
        }
        sharpness=0;
        assert(!spatial_reconstruct(&src.texture,full,0,SRC,SRC,++ticket,NULL));
        sharpness=75;rcas_enabled=0;
        assert(!spatial_reconstruct(&src.texture,full,0,SRC,SRC,++ticket,NULL));
        rcas_enabled=1;
        CHECK(vkQueueWaitIdle(V.q));
        spatial_drop_images();
        assert(atomic_load(&backing.refs)==1);
        vkDestroyImageView(V.dev,backing.view,NULL);
        src.texture.present_backing=NULL;
        spatial_image_drop(&src);
    }
    sharpness=50;g_sfmt=saved;
    assert(comparisons==32);
    printf("native direct/staged RCAS: %u comparisons PASS (RGBA8/BGRA8, alpha and edge patterns)\n",comparisons);
}

static void run_physical(VkFormat source_format) {
    static uint64_t ticket = 100;
    int raw[] = {0, 0, OUT, OUT};
    for (unsigned scale = 50; scale <= 75; scale += 25) {
        int size = OUT * scale / 100;
        int actual[] = {0, 0, size, size};
        VkFormat output_format = g_sfmt;
        g_sfmt = source_format;
        spatial_image src = source_image(size);
        g_sfmt = output_format;
        vk_rs_variant backing = {.image = src.texture.img, .view = src.view, .refs = 1};
        vkimg_t guest = {.w = OUT, .h = OUT, .fmt = source_format, .layout = VK_IMAGE_LAYOUT_GENERAL};
        for (int mode = SP_BILINEAR; mode <= SP_SGSR1; mode++) {
            selected_mode = mode;
            spatial_image *ref = spatial_reconstruct(&src.texture, actual, 0, OUT, OUT, ++ticket, NULL);
            assert(ref);
            begin();
            VkBufferImageCopy region = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0}, {OUT, OUT, 1}};
            vkCmdCopyImageToBuffer(test_cb, ref->texture.img, VK_IMAGE_LAYOUT_GENERAL, pixels, 1, &region);
            vk_img_barrier_all(test_cb);
            complete();
            uint8_t expected[OUT * OUT * 4];
            memcpy(expected, mapped, sizeof expected);

            spatial_image_drop(&g_spatial.image[SP_SOURCE]);
            vk_reconstruction_input input = {
                .backing = &backing,
                .physical = {size, size},
                .logical = {OUT, OUT},
                .valid = {{0, 0}, {size, size}},
                .sampled = src.view,
                .format = source_format,
                .layout = VK_IMAGE_LAYOUT_GENERAL,
                .ticket = ++ticket,
            };
            spatial_image *out = spatial_reconstruct(&guest, raw, 0, OUT, OUT, ticket, &input);
            assert(out && spatial_active == mode && backing.refs > 1);
            int staged = mode != SP_BILINEAR &&
                (source_format != g_sfmt || g_sfmt != VK_FORMAT_R8G8B8A8_UNORM);
            assert((g_spatial.image[SP_SOURCE].texture.img != VK_NULL_HANDLE) == staged);
            begin();
            vkCmdCopyImageToBuffer(test_cb, out->texture.img, VK_IMAGE_LAYOUT_GENERAL, pixels, 1, &region);
            vk_img_barrier_all(test_cb);
            complete();
            spatial_collect_sources();
            assert(backing.refs == 1);
            for (unsigned i = 0; i < sizeof expected; i++)
                assert(abs((int)expected[i] - mapped[i]) <= 1);
        }
        spatial_drop_images();
        assert(backing.refs == 1);
        spatial_image_drop(&src);
    }
    assert(!spatial_reconstruct(&(vkimg_t){.w = OUT, .h = OUT}, raw, 0, OUT, OUT, ++ticket, NULL));
}

// Verify the actual Vulkan linear resolve averages 2x2 samples at 2:1.
static void check_letterbox_copy(void) {
    spatial_image source = source_image(16);
    assert(spatial_image_ready(SP_DISPLAY, OUT, OUT,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, g_sfmt));
    spatial_image *display = &g_spatial.image[SP_DISPLAY];
    begin();
    spatial_prepare_present_target(test_cb, display->texture.img,
        (VkExtent2D){16, 16}, (VkExtent2D){OUT, OUT});
    const VkImageSubresourceLayers color = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const VkImageCopy copy = {color, {0}, color, {8, 8, 0}, {16, 16, 1}};
    vkCmdCopyImage(test_cb, source.texture.img, VK_IMAGE_LAYOUT_GENERAL,
                   display->texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier(test_cb, display->texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    complete();

    readback_pixels(display->texture.img, OUT, OUT);
    const uint8_t black[] = {0, 0, 0, 255};
    assert(!memcmp(mapped, black, sizeof black));
    assert(!memcmp(mapped + 4 * (OUT * OUT - 1), black, sizeof black));
    const uint8_t *picture = mapped + 4 * (11 * OUT + 12);
    assert(picture[0] && picture[2] && picture[3] == 173);
    spatial_image_drop(&source);
    puts("letterbox clear and reconstructed picture copy PASS");
}

// Two-pixel bars are a worst case for a 2:1 bilinear blit: it preserves
// alternating solid black and white. A checkerboard alone cannot distinguish
// a 2x2 box from the four-tap filter. Check fractional reductions too.
static void check_supersample_resolve(void) {
    CHECK(vkQueueWaitIdle(V.q));
    enum { N = 24 };
    const VkImageUsageFlags copy = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    for (int srgb=0; srgb<2; ++srgb) {
        spatial_drop_images();
        g_sfmt = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        assert(spatial_image_ready(SP_OUTPUT, N, N, copy | VK_IMAGE_USAGE_SAMPLED_BIT, spatial_unorm_format(g_sfmt)));
        spatial_image *src=&g_spatial.image[SP_OUTPUT];
        for (unsigned y=0;y<N;y++) for (unsigned x=0;x<N;x++) {
            uint8_t *p=mapped+4*(N*y+x);
            p[0]=(x/2)%2?255:0;
            p[1]=(y/2)%2?255:0;
            p[2]=(x+y)%2?255:0;
            p[3]=173;
        }
        begin();
        barrier(test_cb,src->texture.img,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy upload={0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0},{N,N,1}};
        vkCmdCopyBufferToImage(test_cb,pixels,src->texture.img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&upload);
        barrier(test_cb,src->texture.img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL);
        complete();
        assert(spatial_image_ready(SP_RESOLVE,OUT,OUT,copy|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,g_sfmt));
        spatial_image *dst=&g_spatial.image[SP_RESOLVE];
        VkImageView previous=VK_NULL_HANDLE;
        const unsigned sizes[]={12,18,8,6};
        for (unsigned i=0;i<4;i++) {
            unsigned d=sizes[i], origin=(OUT-d)/2;
            begin();
            spatial_prepare_present_target(test_cb,dst->texture.img,(VkExtent2D){d,d},(VkExtent2D){OUT,OUT});
            assert(!spatial_reduce(test_cb,dst->texture.img,dst->view,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,0,N,N,0));
            assert(!spatial_reduce(test_cb,dst->texture.img,dst->view,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,0,N+1,N,0));
            assert(spatial_reduce(test_cb,dst->texture.img,dst->view,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                  origin,origin,d,d,0));
            assert(src->display_view && (!previous || previous==src->display_view));
            previous=src->display_view;
            barrier(test_cb,dst->texture.img,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL);
            complete();
            readback_pixels(dst->texture.img,OUT,OUT);
            assert(mapped[0]==0 && mapped[3]==255);
            unsigned min=255,max=0;
            for (unsigned y=1;y+1<d;y++) for (unsigned x=1;x+1<d;x++) {
                const uint8_t *p=mapped+4*((y+origin)*OUT+x+origin);
                if (d==12) {
                    int low=srgb?137:64, high=srgb?225:191;
                    assert(abs(p[0]-(x%2?high:low))<=2 && abs(p[1]-(y%2?high:low))<=2);
                }
                if (p[2]<min) min=p[2];
                if (p[2]>max) max=p[2];
                assert(p[3]==173);
            }
            // Source checkerboard filtered in linear light. A single
            // bilinear fetch at 3:1 would reproduce 0/255 aliasing.
            int grey=srgb?188:128;
            assert(max-min<=68 && abs((int)(max+min)/2-grey)<=18);
            fprintf(stderr,"supersample %u -> %u sRGB=%d checker range %u..%u PASS\n",N,d,srgb,min,max);
        }
        // Direct presentation fuses optional color adjustment and writes
        // only the picture rectangle, including when the attachment is sRGB.
        begin();
        assert(spatial_reduce(test_cb,dst->texture.img,dst->view,VK_IMAGE_LAYOUT_GENERAL,0,0,12,12,1));
        barrier(test_cb,dst->texture.img,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL);
        complete();
        readback_pixels(dst->texture.img,12,12);
        const uint8_t *contrast=mapped+4*(12*2+3);
        assert(contrast[0]>(srgb?225:191) && contrast[1]<(srgb?137:64) && contrast[3]==173);

        // A failed optional color attachment can still use the transfer
        // destination. Retain it and avoid retrying on the next frame.
        g_spatial.resolve_extent=(VkExtent2D){12,12};
        fail_spatial_allocation=1;
        assert(spatial_prepare_resolve(N,N,10)==dst && !dst->view && dst->texture.img);
        unsigned attempts=g_spatial.report_alloc_attempts;
        assert(spatial_prepare_resolve(N,N,11)==dst && attempts==g_spatial.report_alloc_attempts);
        src->usage &= ~VK_IMAGE_USAGE_SAMPLED_BIT;
        assert(!spatial_reduce_ready());
    }
    spatial_drop_images();
    g_sfmt=VK_FORMAT_R8G8B8A8_UNORM;
}

// Explicit opt-in because 4K temporal readback on a software ICD is expensive.
// This uses a real source-sized image, not a fabricated extent or shader-only test.
static void check_large_outputs(void) {
    if (!getenv("DM_TEST_LARGE_RECONSTRUCTION")) return;
    CHECK(vkQueueWaitIdle(V.q));
    spatial_drop_images();
    g_sfmt = VK_FORMAT_R8G8B8A8_UNORM;
    static const uint32_t sizes[][4] = {{960,540,1280,720},{1280,720,1920,1080},
        {1920,1080,2560,1440},{2560,1440,3840,2160},
        {1920,1080,3840,2160},{1920,1080,1280,720},{2560,1440,5120,2880}};
    uint64_t ticket = 10000;
    for (unsigned k = 0; k < (getenv("DM_TEST_ULTRA_RECONSTRUCTION") ? 7u : 6u); ++k) {
        uint32_t iw=sizes[k][0], ih=sizes[k][1], ow=sizes[k][2], oh=sizes[k][3];
        if (!spatial_extent_ok(ow, oh, 1) ||
            dm_recon_budget(spatial_local_heap()) < (uint64_t)ow*oh*8 + (uint64_t)iw*ih*8) {
            fprintf(stderr,"large reconstruction SKIP %ux%u: device limits or spatial budget\n",ow,oh);
            continue;
        }
        assert(spatial_image_ready(SP_OUTPUT, iw, ih,
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, g_sfmt));
        spatial_image src = g_spatial.image[SP_OUTPUT];
        g_spatial.image[SP_OUTPUT] = (spatial_image){0};
        begin();
        barrier(test_cb,src.texture.img,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue c = {{0.25f,0.5f,0.75f,0.625f}};
        VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        vkCmdClearColorImage(test_cb,src.texture.img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&c,1,&all);
        barrier(test_cb,src.texture.img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL);
        complete();
        int crop[] = {0,0,(int)iw,(int)ih};
        const int modes[] = {SP_BILINEAR,SP_FSR1,SP_SGSR1,SP_SGSR2};
        for (unsigned m=0; m<sizeof modes/sizeof modes[0]; ++m) {
            if (modes[m]==SP_SGSR2) {
#if SP_TEMPORAL
                if (!(vk_gsr2_variants() & DM_TEMPORAL_2FS) ||
                    dm_recon_budget(spatial_local_heap()) < (uint64_t)ow*oh*16 + 2*DM_RECON_MIB) {
                    fprintf(stderr,"large GSR2 SKIP %ux%u: variant/history budget\n",ow,oh);
                    continue;
                }
#else
                continue;
#endif
            }
            selected_mode=modes[m];
            sharpness=50;
            const int supersampling = iw==1920 && ih==1080 && ow==3840 && oh==2160;
            g_spatial.supersampling = supersampling;
            g_spatial.resolve_extent = supersampling ? (VkExtent2D){iw, ih} : (VkExtent2D){0};
            g_spatial.explicit_target = 1;
            spatial_image *out=spatial_reconstruct(&src.texture,crop,0,ow,oh,++ticket,NULL);
            int expected = ow < iw ? SP_BILINEAR : selected_mode;
            assert(out && spatial_active==expected && out->texture.w==ow && out->texture.h==oh);
            begin();
            VkBufferImageCopy region={0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},
                {(int)(ow/2),(int)(oh/2),0},{1,1,1}};
            vkCmdCopyImageToBuffer(test_cb,out->texture.img,VK_IMAGE_LAYOUT_GENERAL,pixels,1,&region);
            complete();
            assert(abs((int)mapped[0]-64)<=3 && abs((int)mapped[1]-128)<=3 &&
                   abs((int)mapped[2]-191)<=3 && abs((int)mapped[3]-159)<=3);
            fprintf(stderr,"%s %s %ux%u readback PASS\n",ow < iw ? "downsample" : "large",
                    spatial_mode_name(selected_mode),ow,oh);
            if (supersampling) {
                spatial_image *display = spatial_display_resolved(ticket);
                assert(out->display_view && display && display->view);
                assert(display && display->texture.w == iw && display->texture.h == ih);
                assert(!spatial_display_resolved(ticket - 1));
                begin();
                region.imageOffset=(VkOffset3D){(int)(iw/2),(int)(ih/2),0};
                vkCmdCopyImageToBuffer(test_cb,display->texture.img,VK_IMAGE_LAYOUT_GENERAL,pixels,1,&region);
                complete();
                assert(abs((int)mapped[0]-64)<=3 && abs((int)mapped[1]-128)<=3 &&
                    abs((int)mapped[2]-191)<=3 && abs((int)mapped[3]-159)<=3);
                fprintf(stderr,"supersampling %s 3840x2160 -> 1920x1080 readback PASS\n",spatial_mode_name(selected_mode));
            }
        }
        CHECK(vkQueueWaitIdle(V.q));
        spatial_drop_images();
        spatial_image_drop(&src);
    }
}

#ifdef SGSR2_HOST_PROBE
#include "vk_gsr2_probe.inc"
#endif

#ifdef GUEST_ENLARGEMENT_PROBE
#include "vk_guest_enlargement_probe.inc"
#endif
#ifdef SGSR2_HOST_PROBE
#include "vk_easu_equivalence.inc"
#endif

int main(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "nx2androidX spatial test",
        1, NULL, 0, VK_API_VERSION_1_3};
    VkInstanceCreateInfo instance_info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app};
    VkInstance instance;
    CHECK(vkCreateInstance(&instance_info, NULL, &instance));
    uint32_t count = 1;
    VkResult result = vkEnumeratePhysicalDevices(instance, &count, &V.pd);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) return 77;
    if (!count) return 77;
    vkGetPhysicalDeviceProperties(V.pd, &V.props);
    if (V.props.apiVersion < VK_API_VERSION_1_3) return 77;
    vkGetPhysicalDeviceMemoryProperties(V.pd, &V.mem);
    VkPhysicalDeviceDynamicRenderingFeatures dynamic = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &dynamic};
#ifdef GUEST_ENLARGEMENT_PROBE
    VkPhysicalDeviceVulkan11Features v11 = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    dynamic.pNext = &v11;
#endif
    vkGetPhysicalDeviceFeatures2(V.pd, &features);
#ifdef GUEST_ENLARGEMENT_PROBE
    if (!v11.shaderDrawParameters) return 77;
    v11 = (VkPhysicalDeviceVulkan11Features){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .shaderDrawParameters = VK_TRUE,
    };
#endif
    if (!dynamic.dynamicRendering) return 77;
    vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &count, NULL);
    VkQueueFamilyProperties families[count];
    vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &count, families);
    while (V.qf < count && !(families[V.qf].queueFlags & VK_QUEUE_GRAPHICS_BIT)) V.qf++;
    if (V.qf >= count) return 77;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, V.qf, 1, &priority};
    VkPhysicalDeviceFeatures enabled = {.shaderImageGatherExtended = features.features.shaderImageGatherExtended};
    VkDeviceCreateInfo device = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &dynamic, 0, 1, &queue,
        0, NULL, 0, NULL, &enabled};
    CHECK(vkCreateDevice(V.pd, &device, NULL, &V.dev));
    vkGetDeviceQueue(V.dev, V.qf, 0, &V.q);
    V.has_dynrender = 1;
    setup_buffers();
#ifdef GUEST_ENLARGEMENT_PROBE
    check_guest_enlargement();
#endif

#ifdef SGSR2_HOST_PROBE
    check_temporal();
    check_easu_equivalence();
#else
    run_spatial();
    check_spatial_slider();
    check_native_direct_rcas();
    run_physical(g_sfmt);
    g_sfmt = VK_FORMAT_R8G8B8A8_SRGB;
    run_spatial();
    check_spatial_slider();
    run_physical(g_sfmt);
    // Surfaces may select an sRGB swapchain even for an UNORM window image.
    run_physical(VK_FORMAT_R8G8B8A8_UNORM);
#endif
    check_letterbox_copy();
    check_supersample_resolve();
    check_large_outputs();
    CHECK(vkDeviceWaitIdle(V.dev));
    spatial_drop_images();
    if (g_spatial.queries) vkDestroyQueryPool(V.dev, g_spatial.queries, NULL);
    for (int i = 0; i < SP_SLOTS; i++) vkDestroyFence(V.dev, g_spatial.fence[i], NULL);
    vkDestroyCommandPool(V.dev, g_spatial.commands, NULL);
    for (int i = 0; i < SP_PASS_COUNT; i++)
        if (g_spatial.pipeline[i]) vkDestroyPipeline(V.dev, g_spatial.pipeline[i], NULL);
    vkDestroyPipelineLayout(V.dev, g_spatial.layout, NULL);
    vkDestroyDescriptorPool(V.dev, g_spatial.pool, NULL);
    vkDestroyDescriptorSetLayout(V.dev, g_spatial.dsl, NULL);
    vkDestroySampler(V.dev, g_spatial.sampler, NULL);
    vkDestroyCommandPool(V.dev, test_pool, NULL);
    vkUnmapMemory(V.dev, host_memory);
    vkDestroyBuffer(V.dev, pixels, NULL);
    vkFreeMemory(V.dev, host_memory, NULL);
    vkDestroyDevice(V.dev, NULL);
    vkDestroyInstance(instance, NULL);
#ifndef SGSR2_HOST_PROBE
    puts("spatial reconstruction passed (UNORM and sRGB, physical 50% and 75%, native bypass at 100%)");
#endif
}
