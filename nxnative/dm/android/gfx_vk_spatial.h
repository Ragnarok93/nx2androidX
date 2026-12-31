// Present-thread-owned spatial reconstruction. All work uses the graphics queue.
int vk_pass_dump_user_active(void);
#include <time.h>
#include "gfx_vk_reconstruction_limits.h"

#if !defined(SPATIAL_HOST_PROBE) || defined(SGSR2_HOST_PROBE)
#include "gfx_vk_gsr2.h"
#include "gfx_vk_flow_budget.h"
#define SP_TEMPORAL 1
#else
#define SP_TEMPORAL 0
#endif

enum { SP_EASU, SP_RCAS, SP_GSR1, SP_VIVID, SP_PASS_COUNT };
enum { SP_SOURCE, SP_INTERMEDIATE, SP_DISPLAY, SP_OUTPUT, SP_FLOW0, SP_FLOW1, SP_RESOLVE, SP_IMAGE_COUNT };
enum { SP_SLOTS = 8, SP_QUERY_STRIDE = 10, SP_SETS = SP_OUTPUT + 1 };

typedef struct {
    vkimg_t texture;
    VkImageView view, display_view;
    int display_view_failed;
    VkImageUsageFlags usage;
    VkFormat view_fmt;
    VkFence last_use;
    VkDeviceSize bytes;
} spatial_image;

static struct {
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkDescriptorPool pool;
    VkDescriptorSet set[SP_SETS], direct_set[SP_SLOTS];
    VkSampler sampler;
    VkPipeline pipeline[SP_PASS_COUNT];
    VkFormat fmt;
    unsigned failed_passes;
    int setup_failed;
    spatial_image image[SP_IMAGE_COUNT];
    VkCommandPool commands;
    VkCommandBuffer cb[SP_SLOTS];
    VkFence fence[SP_SLOTS];
    vk_rs_variant *source[SP_SLOTS];
    unsigned live_sources;
    VkQueryPool queries;
    uint32_t timestamp_bits;
    unsigned slot, encoding;
    // Valid only for the successfully submitted ticket, at SP_OUTPUT extent.
    VkImageView motion_view;
    int motion_native;
    float flow_budget_ms;
    uint32_t flow_cadence_us;
    int flow_pressure, explicit_target, supersampling;
    unsigned replay_flags;
    uint64_t ticket, attempted_ticket, retry_after, rcas_retry_after, measured_ticket;
    uint64_t coordination_deferred_ticket, temporal_inapplicable_ticket;
    uint64_t report_alloc_wait_ns, report_slot_wait_ns;
    unsigned report_alloc_attempts, report_allocations, report_alloc_waits;
    int image_reclaim_pending;
    uint64_t query_ticket[SP_SLOTS];
    int query_mode[SP_SLOTS], measured_mode;
    VkExtent2D query_input[SP_SLOTS], query_output[SP_SLOTS], measured_input, measured_output;
    float query_budget[SP_SLOTS], measured_budget;
    uint32_t query_cadence[SP_SLOTS], measured_cadence;
    uint64_t query_epoch[SP_SLOTS], measured_epoch;
    dm_recon_shared_retry shared_output_retry, resolve_retry;
    VkExtent2D resolve_extent;
    uint64_t resolve_ticket;
    double gpu_ms, measured_stage_ms[4];
    uint64_t query_history_epoch[SP_SLOTS], measured_history_epoch;
    int query_history_reset[SP_SLOTS], measured_history_reset;
    int submit_failed, report_physical, report_sharpness_requested, report_sharpness_applied;
    VkExtent2D report_input, report_allocated;
    VkImage report_image;
    int report_crop[4], report_recorded;
    uint64_t report_completed_ticket, completion_ticket[SP_SLOTS];
} g_spatial;

#if SP_TEMPORAL
_Static_assert(SP_SLOTS == VK_GSR2_SLOTS, "shared reconstruction fence ring");
static struct {
    vk_gsr2 *ctx;
    VkFence fence;
    VkFormat format, source_format;
    VkExtent2D render, output, candidate_render, candidate_output;
    unsigned stable_frames;
    int crop[4], flip_y, physical;
    unsigned next, resource_failures, resource_streak;
    dm_flow_budget policy;
    uint64_t query_generation[SP_SLOTS];
    uint64_t ticket, retry_after, history_epoch, pending_epoch, last_real_ticket;
    float budget_ms[SP_SLOTS];
} g_flow;
#endif

static void spatial_image_drop(spatial_image *s) {
    if (s->display_view && s->display_view != s->view)
        vkDestroyImageView(V.dev, s->display_view, NULL);
    if (s->view) vkDestroyImageView(V.dev, s->view, NULL);
    if (s->texture.img) vkDestroyImage(V.dev, s->texture.img, NULL);
    if (s->texture.mem) vkFreeMemory(V.dev, s->texture.mem, NULL);
    *s = (spatial_image){0};
}

static void spatial_forget_fence(VkFence fence) {
#if SP_TEMPORAL
    if (g_flow.fence == fence) g_flow.fence = VK_NULL_HANDLE;
#endif
    for (int i = 0; i < SP_IMAGE_COUNT; i++)
        if (g_spatial.image[i].last_use == fence) g_spatial.image[i].last_use = VK_NULL_HANDLE;
}

static void spatial_release_source(unsigned slot) {
    vk_rs_variant_destroy(g_spatial.source[slot]);
    g_spatial.source[slot] = NULL;
    g_spatial.live_sources &= ~(1u << slot);
}

static void spatial_collect_sources(void) {
    for (unsigned mask = g_spatial.live_sources; mask; mask &= mask - 1) {
        unsigned slot = (unsigned)__builtin_ctz(mask);
        if (vkWaitForFences(V.dev, 1, &g_spatial.fence[slot], VK_TRUE, 0) == VK_SUCCESS)
            spatial_release_source(slot);
    }
}

static void spatial_drop_images(void) {
    // Surface destruction is not itself a GPU retirement certificate. Check
    // all reconstruction and downstream consumers before releasing anything.
    // The normal teardown has already drained WSI; these probes never wait.
    for (unsigned i = 0; i < SP_SLOTS; i++)
        if ((g_spatial.live_sources & (1u << i)) &&
            (!g_spatial.fence[i] || vkWaitForFences(V.dev, 1, &g_spatial.fence[i], VK_TRUE, 0) != VK_SUCCESS)) return;
    for (int i = 0; i < SP_IMAGE_COUNT; i++)
        if (g_spatial.image[i].last_use &&
            vkWaitForFences(V.dev, 1, &g_spatial.image[i].last_use, VK_TRUE, 0) != VK_SUCCESS) return;
#if SP_TEMPORAL
    if (g_flow.fence && vkWaitForFences(V.dev, 1, &g_flow.fence, VK_TRUE, 0) != VK_SUCCESS) return;
    vk_gsr2_destroy(g_flow.ctx);
    memset(&g_flow, 0, sizeof g_flow);
#endif
    for (unsigned i = 0; i < SP_SLOTS; i++) spatial_release_source(i);
    for (int i = 0; i < SP_IMAGE_COUNT; i++) spatial_image_drop(&g_spatial.image[i]);
    g_spatial.ticket = g_spatial.attempted_ticket = g_spatial.retry_after = g_spatial.rcas_retry_after = 0;
    g_spatial.coordination_deferred_ticket = 0;
    g_spatial.temporal_inapplicable_ticket = 0;
    memset(g_spatial.query_ticket, 0, sizeof g_spatial.query_ticket);
    memset(g_spatial.completion_ticket, 0, sizeof g_spatial.completion_ticket);
    g_spatial.measured_ticket = 0;
    dm_recon_shared_succeeded(&g_spatial.shared_output_retry);
    dm_recon_shared_succeeded(&g_spatial.resolve_retry);
    g_spatial.resolve_extent = (VkExtent2D){0};
    g_spatial.supersampling = 0;
    g_spatial.resolve_ticket = 0;
}

static VkFormat spatial_unorm_format(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
        default: return fmt;
    }
}

static int spatial_pipeline_ready(int pass) {
    if (!V.has_dynrender || g_spatial.setup_failed) return 0;
    VkResult r = VK_SUCCESS;
    if (!g_spatial.dsl) {
        VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo dc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &binding};
        r = vkCreateDescriptorSetLayout(V.dev, &dc, NULL, &g_spatial.dsl);
        VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
        VkPipelineLayoutCreateInfo lc = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_spatial.dsl, 1, &pc};
        if (!r) r = vkCreatePipelineLayout(V.dev, &lc, NULL, &g_spatial.layout);
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SP_SETS + SP_SLOTS};
        VkDescriptorPoolCreateInfo pool = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, SP_SETS + SP_SLOTS, 1, &ps};
        if (!r) r = vkCreateDescriptorPool(V.dev, &pool, NULL, &g_spatial.pool);
        VkDescriptorSetLayout ls[SP_SETS];
        for (unsigned i = 0; i < SP_SETS; i++) ls[i] = g_spatial.dsl;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_spatial.pool, SP_SETS, ls};
        if (!r) r = vkAllocateDescriptorSets(V.dev, &ai, g_spatial.set);
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        if (!r) r = vkCreateSampler(V.dev, &si, NULL, &g_spatial.sampler);
    }
    if (r) {
        g_spatial.setup_failed = 1;
        return 0;
    }
    if (g_spatial.fmt != g_sfmt) {
        // A swapchain format change retires its pending submissions before this point.
        for (int i = 0; i < SP_PASS_COUNT; i++) {
            if (g_spatial.pipeline[i]) vkDestroyPipeline(V.dev, g_spatial.pipeline[i], NULL);
            g_spatial.pipeline[i] = VK_NULL_HANDLE;
        }
        g_spatial.fmt = g_sfmt;
        g_spatial.failed_passes = 0;
    }
    if (g_spatial.pipeline[pass]) return 1;
    if (g_spatial.failed_passes & (1u << pass)) return 0;
    static const uint32_t *const words[] = {
        fsr_easu_frag_spv, fsr_rcas_frag_spv, gsr1_frag_spv, vivid_frag_spv
    };
    static const size_t sizes[] = {
        sizeof fsr_easu_frag_spv, sizeof fsr_rcas_frag_spv, sizeof gsr1_frag_spv, sizeof vivid_frag_spv
    };
    VkShaderModule module[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkShaderModuleCreateInfo vert = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof fsr_vert_spv, fsr_vert_spv};
    VkShaderModuleCreateInfo frag = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizes[pass], words[pass]};
    r = vkCreateShaderModule(V.dev, &vert, NULL, &module[0]);
    if (!r) r = vkCreateShaderModule(V.dev, &frag, NULL, &module[1]);
    if (!r) {
        VkPipelineShaderStageCreateInfo ss[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, module[0], "main", NULL},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, module[1], "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {0, 0, 0, 0, 0, 0, 0, 0xf};
        VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, states};
        VkFormat attachment = pass == SP_VIVID ? g_sfmt : spatial_unorm_format(g_sfmt);
        VkPipelineRenderingCreateInfo rendering = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &attachment};
        VkGraphicsPipelineCreateInfo gc = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering, 0, 2, ss,
            &vi, &ia, NULL, &vs, &rs, &ms, NULL, &blend, &dynamic, g_spatial.layout, VK_NULL_HANDLE};
        r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &gc, NULL, &g_spatial.pipeline[pass]);
    }
    for (int i = 0; i < 2; i++)
        if (module[i]) vkDestroyShaderModule(V.dev, module[i], NULL);
    if (r) {
        g_spatial.failed_passes |= 1u << pass;
        VKLOG("[upscale] raster pipeline %d unavailable (%d)", pass, r);
        return 0;
    }
    vk_pipeline_cache_changed();
    return 1;
}

#include "gfx_vk_format_properties.h"
#include "gfx_vk_fence_wait.h"

static VkFormatFeatureFlags spatial_features(VkFormat fmt) {
    VkFormatProperties props = format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, fmt);
    return props.optimalTilingFeatures;
}

// Capacity limits are separate from resolution: actual memory requirements
// are checked below. A heap-size fraction is NOT a free-memory measurement.
static uint64_t spatial_local_heap(void) {
    uint64_t heap = 0;
    for (uint32_t i = 0; i < V.mem.memoryHeapCount; ++i)
        if ((V.mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) &&
            V.mem.memoryHeaps[i].size > heap) heap = V.mem.memoryHeaps[i].size;
    return heap;
}
static int spatial_extent_ok(uint32_t w, uint32_t h, int raster) {
    uint32_t limit = V.props.limits.maxImageDimension2D;
    if (!dm_recon_extent_ok(w, h, limit, limit)) return 0;
    return !raster || dm_recon_extent_ok(w, h, V.props.limits.maxFramebufferWidth,
                                          V.props.limits.maxFramebufferHeight);
}
static uint64_t spatial_clock_ns(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}
static VkResult spatial_wait(VkFence fence, uint64_t *elapsed, int required) {
    int measure = vk_pass_dump_user_active();
    uint64_t before = measure ? spatial_clock_ns() : 0;
    VkResult result = vk_wait_one_fence(vkWaitForFences, V.dev, fence, required);
    if (before) {
        uint64_t after = spatial_clock_ns();
        if (after >= before) *elapsed += after - before;
    }
#ifndef SPATIAL_HOST_PROBE
    if (result != VK_SUCCESS && (required || result != VK_TIMEOUT))
        present_fence_failure(required ? "reconstruction slot" : "reconstruction reclaim", result);
#endif
    return result;
}
static int spatial_image_matches(const spatial_image *s, uint32_t w, uint32_t h,
                                 VkImageUsageFlags usage, VkFormat view_fmt) {
    return s->texture.img && s->texture.w == w && s->texture.h == h &&
        s->texture.fmt == g_sfmt && s->view_fmt == view_fmt && (s->usage & usage) == usage;
}
static int spatial_image_ready(int index, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkFormat view_fmt) {
    spatial_image *s = &g_spatial.image[index];
    if (spatial_image_matches(s, w, h, usage, view_fmt)) return 1;
    if (!spatial_extent_ok(w, h, (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0)) return 0;
    // A resize may replace this image only after its last user retires.
    // Keep the old image and try again on the next frame if it is busy.
    if (s->last_use) {
        g_spatial.report_alloc_waits++;
        VkResult result = spatial_wait(s->last_use, &g_spatial.report_alloc_wait_ns, 0);
        if (result != VK_SUCCESS) {
            g_spatial.image_reclaim_pending = result == VK_TIMEOUT;
            return 0;
        }
    }
    VkImageCreateFlags flags = view_fmt != g_sfmt ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    VkImageFormatProperties props;
    if (vkGetPhysicalDeviceImageFormatProperties(V.pd, g_sfmt, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, usage, flags, &props) ||
        !dm_recon_extent_ok(w, h, props.maxExtent.width, props.maxExtent.height)) return 0;
    uint64_t used = 0;
    for (unsigned i = 0; i < SP_IMAGE_COUNT; ++i)
        if (i != (unsigned)index) used += g_spatial.image[i].bytes;

    g_spatial.report_alloc_attempts++;
    spatial_image_drop(s);
    vkimg_t *t = &s->texture;
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, flags, VK_IMAGE_TYPE_2D, g_sfmt,
        {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, usage,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VkResult r = vkCreateImage(V.dev, &ic, NULL, &t->img);
    if (!r) {
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(V.dev, t->img, &req);
        uint32_t type = vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        if (type == UINT32_MAX || req.size > props.maxResourceSize ||
            !dm_recon_fits(dm_recon_budget(spatial_local_heap()), used, req.size))
            r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        else {
            s->bytes = req.size;
            VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type};
            r = vkAllocateMemory(V.dev, &ma, NULL, &t->mem);
        }
    }
    if (!r) r = vkBindImageMemory(V.dev, t->img, t->mem, 0);
    if (!r && (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, t->img,
            VK_IMAGE_VIEW_TYPE_2D, view_fmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        r = vkCreateImageView(V.dev, &vi, NULL, &s->view);
    }
    if (r) {
        spatial_image_drop(s);
        VKLOG("[upscale] image %ux%u (usage %#x) unavailable: %d", w, h, usage, r);
        return 0;
    }
    t->fmt = g_sfmt; t->w = w; t->h = h;
    t->samples = t->layers = t->levels = t->d = 1;
    t->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    t->layout = VK_IMAGE_LAYOUT_GENERAL;
    s->usage = usage;
    s->view_fmt = view_fmt;
    g_spatial.report_allocations++;
    if (index < SP_OUTPUT && (usage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
        VkDescriptorImageInfo info = {g_spatial.sampler, s->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_spatial.set[index],
            0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &info};
        vkUpdateDescriptorSets(V.dev, 1, &write, 0, NULL);
    }
    return 1;
}

typedef struct { float sizes[4], origin[2], sharpness, padding; } spatial_constants;
static void spatial_draw(VkCommandBuffer cb, int pass, VkDescriptorSet set, VkImageView view,
                     int x, int y, uint32_t w, uint32_t h, spatial_constants c) {
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, view,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED,
        pass == SP_VIVID && !c.sizes[0] ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0,
        {{x, y}, {w, h}}, 1, 0, 1, &ca, NULL, NULL};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_spatial.pipeline[pass]);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_spatial.layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, g_spatial.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof c, &c);
    VkViewport vp = {(float)x, (float)y, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{x, y}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
}

#if !defined(SPATIAL_HOST_PROBE) || defined(NATIVE_RCAS_HOST_PROBE)
// The lease owns this view for as long as the cache or any asynchronous
// consumer owns the image. Only the serialized presenter creates it lazily.
// Direct spatial sampling is equivalent to staging only for a full,
// unflipped image in the same linear 8-bit encoding.
static VkImageView spatial_native_sample_view(const vkimg_t *src, VkFormat sample_fmt,
        VkFormatFeatureFlags features, unsigned slot) {
    const VkFormatFeatureFlags sampling = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (!src || !src->present_backing || src->fmt != g_sfmt || src->fmt != sample_fmt ||
        (src->fmt != VK_FORMAT_R8G8B8A8_UNORM && src->fmt != VK_FORMAT_B8G8R8A8_UNORM) ||
        (features & sampling) != sampling || !(src->usage & VK_IMAGE_USAGE_SAMPLED_BIT) ||
        src->aspect != VK_IMAGE_ASPECT_COLOR_BIT || src->vtype != VK_IMAGE_VIEW_TYPE_2D ||
        src->layout != VK_IMAGE_LAYOUT_GENERAL || src->d != 1 || src->layers != 1 ||
        src->levels != 1 || src->samples != 1) return VK_NULL_HANDLE;
    vk_rs_variant *v = src->present_backing;
    if (!v->image || v->image != src->img || v->format != src->fmt ||
        v->aspect != src->aspect || v->layout != src->layout ||
        v->physical_w != src->w || v->physical_h != src->h ||
        v->logical_w != src->w || v->logical_h != src->h) return VK_NULL_HANDLE;
    VkDescriptorSet *set = &g_spatial.direct_set[slot];
    if (!*set) {
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL,
            g_spatial.pool, 1, &g_spatial.dsl};
        if (vkAllocateDescriptorSets(V.dev, &ai, set)) return VK_NULL_HANDLE;
    }
    if (!v->view) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, v->image,
            VK_IMAGE_VIEW_TYPE_2D, v->format, {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY}, {v->aspect, 0, 1, 0, 1}};
        VkImageView view = VK_NULL_HANDLE;
        if (vkCreateImageView(V.dev, &vi, NULL, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
        v->view = view;
    }
    return v->view;
}
#endif

// Only linear 8-bit UNORM has the same interpretation before and after
// the old float-to-output blit. Keep the staged path for sRGB, packed
// higher precision, and unavailable per-slot descriptors.
static int spatial_flow_rcas_ready(unsigned slot) {
    if (g_sfmt != VK_FORMAT_R8G8B8A8_UNORM &&
        g_sfmt != VK_FORMAT_B8G8R8A8_UNORM) return 0;
    const char *staged=getenv("DM_GSR2_STAGED_RCAS");
    if (staged && atoi(staged)) return 0;
    VkDescriptorSet *set=&g_spatial.direct_set[slot];
    if (!*set) {
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL,
            g_spatial.pool, 1, &g_spatial.dsl};
        if (vkAllocateDescriptorSets(V.dev, &ai, set)) return 0;
    }
    return 1;
}

static void spatial_blit(VkCommandBuffer cb, VkImage src, VkImage dst, const int rect[4],
                         uint32_t w, uint32_t h, int flip_y, VkFilter filter) {
    VkImageBlit blit = {
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        {{rect[0], rect[1], 0}, {rect[0] + rect[2], rect[1] + rect[3], 1}},
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int)w, (int)h, 1}}
    };
    if (flip_y) {
        blit.srcOffsets[0].y = blit.srcOffsets[1].y;
        blit.srcOffsets[1].y = rect[1];
    }
    vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);
}

static int spatial_commands_ready(void) {
    if (g_spatial.submit_failed) return 0;
    if (g_spatial.commands) return 1;
    VkCommandPoolCreateInfo pool = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf};
    VkResult r = vkCreateCommandPool(V.dev, &pool, NULL, &g_spatial.commands);
    VkCommandBufferAllocateInfo alloc = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL,
        g_spatial.commands, VK_COMMAND_BUFFER_LEVEL_PRIMARY, SP_SLOTS};
    if (!r) r = vkAllocateCommandBuffers(V.dev, &alloc, g_spatial.cb);
    VkFenceCreateInfo fence = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT};
    for (int i = 0; i < SP_SLOTS && !r; i++) r = vkCreateFence(V.dev, &fence, NULL, &g_spatial.fence[i]);
    if (r) {
        g_spatial.submit_failed = 1;
        return 0;
    }

    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &families, NULL);
    if (V.qf < families) {
        VkQueueFamilyProperties *props = calloc(families, sizeof(*props));
        if (props) {
            vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &families, props);
            if (V.qf < families) g_spatial.timestamp_bits = props[V.qf].timestampValidBits;
            free(props);
        }
    }
    VkQueryPoolCreateInfo queries = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0,
        VK_QUERY_TYPE_TIMESTAMP, SP_QUERY_STRIDE * SP_SLOTS};
    if (g_spatial.timestamp_bits &&
        vkCreateQueryPool(V.dev, &queries, NULL, &g_spatial.queries)) g_spatial.queries = VK_NULL_HANDLE;
    return 1;
}

static void spatial_read_timing(unsigned slot, uint64_t decision_ticket) {
    (void)decision_ticket;
    uint64_t stamp[SP_QUERY_STRIDE];
    if (!g_spatial.queries || !g_spatial.query_ticket[slot]) return;
    uint64_t measured_ticket = g_spatial.query_ticket[slot];
    g_spatial.query_ticket[slot] = 0; // This retired slot is consumed once.
    g_spatial.measured_ticket = 0; // Missing result is not a fresh measurement.
    g_spatial.gpu_ms = 0;
    unsigned count = g_spatial.query_mode[slot] == SP_SGSR2 ? SP_QUERY_STRIDE : 2;
    memset(g_spatial.measured_stage_ms, 0, sizeof g_spatial.measured_stage_ms);
    g_spatial.measured_history_epoch = 0;
    g_spatial.measured_history_reset = 0;
    if (vkGetQueryPoolResults(V.dev, g_spatial.queries, SP_QUERY_STRIDE * slot, count,
                              count * sizeof stamp[0], stamp, sizeof stamp[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        uint32_t bits = g_spatial.timestamp_bits;
        uint64_t mask = bits >= 64 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
        g_spatial.gpu_ms = ((stamp[1] - stamp[0]) & mask) * (double)V.props.limits.timestampPeriod / 1e6;
        g_spatial.measured_ticket = measured_ticket;
        g_spatial.measured_mode = g_spatial.query_mode[slot];
        g_spatial.measured_input = g_spatial.query_input[slot];
        g_spatial.measured_output = g_spatial.query_output[slot];
        g_spatial.measured_budget = g_spatial.query_budget[slot];
        g_spatial.measured_cadence = g_spatial.query_cadence[slot];
        g_spatial.measured_epoch = g_spatial.query_epoch[slot];
        if (count == SP_QUERY_STRIDE) {
            for (unsigned i = 0; i < 4; ++i)
                g_spatial.measured_stage_ms[i] = ((stamp[3 + 2*i] - stamp[2 + 2*i]) & mask) *
                    (double)V.props.limits.timestampPeriod / 1e6;
            g_spatial.measured_history_epoch = g_spatial.query_history_epoch[slot];
            g_spatial.measured_history_reset = g_spatial.query_history_reset[slot];
        }
#if SP_TEMPORAL
        if (g_spatial.measured_mode == SP_SGSR2)
            dm_flow_budget_observe(&g_flow.policy, g_flow.query_generation[slot],
                measured_ticket, decision_ticket, g_flow.budget_ms[slot], g_spatial.gpu_ms);
#endif
    }
}

// The next recording slot has already been fence-waited. If it holds a
// pending measurement, retire it before reuse. Otherwise look for the
// oldest outstanding query on this single graphics queue. Poll at most one
// fence, never block on a different slot and never publish two samples in
// one capture row. Retiring a query does not retire its command resources.
static void spatial_retire_timing(unsigned reuse_slot, uint64_t decision_ticket) {
    if (!g_spatial.queries) return;
    if (g_spatial.query_ticket[reuse_slot]) {
        spatial_read_timing(reuse_slot, decision_ticket);
        return;
    }
    unsigned oldest = SP_SLOTS;
    for (unsigned i = 0; i < SP_SLOTS; ++i) {
        uint64_t ticket = g_spatial.query_ticket[i];
        if (!ticket || ticket >= decision_ticket) continue;
        if (oldest == SP_SLOTS || ticket < g_spatial.query_ticket[oldest]) oldest = i;
    }
    if (oldest != SP_SLOTS &&
        vkWaitForFences(V.dev, 1, &g_spatial.fence[oldest], VK_TRUE, 0) == VK_SUCCESS)
        spatial_read_timing(oldest, decision_ticket);
}

static int spatial_active, spatial_requested = -1;
static const char *spatial_reason;

static void spatial_report(int requested, int active, const char *reason, uint64_t ticket) {
    int changed = requested != spatial_requested || active != spatial_active || reason != spatial_reason;
    spatial_requested = requested;
    spatial_active = active;
    spatial_reason = reason;
    if (changed || (ticket % 120 == 0 && vk_pass_dump_user_active())) {
        if (g_spatial.measured_ticket)
            VKLOG("[upscale] real frame %llu, requested %s, active %s, %s, GPU %.3f ms (%s frame %llu)",
                  (unsigned long long)ticket, spatial_mode_name(requested), spatial_mode_name(active),
                  reason ? reason : "ready", g_spatial.gpu_ms, spatial_mode_name(g_spatial.measured_mode),
                  (unsigned long long)g_spatial.measured_ticket);
        else
            VKLOG("[upscale] real frame %llu, requested %s, active %s, %s",
                  (unsigned long long)ticket, spatial_mode_name(requested), spatial_mode_name(active),
                  reason ? reason : "ready");
    }
}

#if SP_TEMPORAL
static void spatial_flow_release(void) {
    if (g_flow.fence && vkWaitForFences(V.dev, 1, &g_flow.fence, VK_TRUE, 0) != VK_SUCCESS)
        return;
    for (unsigned i = SP_FLOW0; i <= SP_FLOW1; ++i)
        if (g_spatial.image[i].last_use &&
            vkWaitForFences(V.dev, 1, &g_spatial.image[i].last_use, VK_TRUE, 0) != VK_SUCCESS)
            return;
    vk_gsr2_destroy(g_flow.ctx);
    g_flow.ctx = NULL;
    g_flow.fence = VK_NULL_HANDLE;
    g_flow.ticket = 0;
    for (unsigned i = SP_FLOW0; i <= SP_FLOW1; ++i) spatial_image_drop(&g_spatial.image[i]);
}

static void spatial_flow_defer(uint64_t ticket) {
    g_flow.ticket = 0;
    g_flow.resource_streak = 0;
    g_flow.retry_after = dm_flow_resource_defer(&g_flow.resource_failures, ticket);
    dm_flow_budget_retire_samples(&g_flow.policy);
}

static int spatial_flow_ready(uint32_t iw, uint32_t ih, uint32_t w, uint32_t h,
                              VkFormat format, const int crop[4], int flip_y,
                              int physical, uint64_t ticket) {
    if (ticket < g_flow.retry_after || iw > w || ih > h || iw < 16 || ih < 16 ||
        !spatial_extent_ok(iw, ih, 0) || !spatial_extent_ok(w, h, 1)) return 0;
    if (g_flow.candidate_render.width != iw || g_flow.candidate_render.height != ih ||
        g_flow.candidate_output.width != w || g_flow.candidate_output.height != h) {
        g_flow.candidate_render = (VkExtent2D){iw, ih};
        g_flow.candidate_output = (VkExtent2D){w, h};
        g_flow.stable_frames = 0;
    }
    if (g_flow.stable_frames < 3) g_flow.stable_frames++;
    if (g_flow.ctx && (g_flow.render.width != iw || g_flow.render.height != ih ||
                      g_flow.output.width != w || g_flow.output.height != h ||
                      g_flow.format != g_sfmt)) {
        // Reallocating during an adaptive transition must not wait behind
        // an in-flight frame. The spatial path handles this frame instead.
        if (g_flow.stable_frames < 3) return 0;
        spatial_flow_release();
        if (g_flow.ctx) return 0;
    }
    if (!g_flow.ctx) {
        VkFormatFeatureFlags color = spatial_features(g_sfmt);
        const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if ((color & required) != required ||
            !(spatial_features(VK_FORMAT_R16G16B16A16_SFLOAT) & VK_FORMAT_FEATURE_BLIT_SRC_BIT))
            goto unavailable;
        g_flow.render = (VkExtent2D){iw, ih};
        g_flow.output = (VkExtent2D){w, h};
        g_flow.format = g_sfmt;
        g_flow.ctx = vk_gsr2_create_image(g_flow.render, g_flow.output,
            dm_recon_budget(spatial_local_heap()));
        if (!g_flow.ctx) goto unavailable;
    }
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!spatial_image_ready(SP_FLOW0, iw, ih, usage, g_sfmt) ||
        !spatial_image_ready(SP_FLOW1, iw, ih, usage, g_sfmt)) goto unavailable;
    if (g_flow.source_format != format || g_flow.flip_y != flip_y ||
        g_flow.physical != physical || memcmp(g_flow.crop, crop, sizeof g_flow.crop))
        g_flow.ticket = 0;
    g_flow.source_format = format;
    g_flow.flip_y = flip_y;
    g_flow.physical = physical;
    memcpy(g_flow.crop, crop, sizeof g_flow.crop);
    return 1;

unavailable:
    spatial_flow_release();
    spatial_flow_defer(ticket);
    return 0;
}

static int spatial_flow_record(VkCommandBuffer cb, unsigned slot, VkImage image,
                               const int crop[4], int flip_y, uint64_t ticket,
                               spatial_image *output, int direct_post, float sharpness) {
    spatial_image *current = &g_spatial.image[SP_FLOW0 + g_flow.next];
    const int cut = !g_flow.ticket || ticket - g_flow.ticket != 1;
    const unsigned first_query = SP_QUERY_STRIDE * slot;
    if (g_spatial.queries)
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_spatial.queries, first_query + 2);
    spatial_image *previous = cut ? current : &g_spatial.image[SP_FLOW0 + (g_flow.next ^ 1)];
    barrier(cb, current->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    spatial_blit(cb, image, current->texture.img, crop, g_flow.render.width, g_flow.render.height,
                 flip_y, VK_FILTER_NEAREST);
    barrier(cb, current->texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    if (g_spatial.queries)
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_spatial.queries, first_query + 3);
    // Advance only the tentative epoch on a discontinuity; publication follows submit.
    g_flow.pending_epoch = g_flow.history_epoch + (cut ? 1 : 0);
    dm_temporal_frame frame = {.ticket = ticket, .stream = 1, .epoch = g_flow.pending_epoch,
        .iw = g_flow.render.width, .ih = g_flow.render.height,
        .ow = g_flow.output.width, .oh = g_flow.output.height,
        .inputs = DM_TEMPORAL_IMAGE_PAIR, .variants = DM_TEMPORAL_2FS,
        .real = 1, .memory_ok = 1, .cut = cut};
    vk_gsr2_output result;
    const vk_gsr2_inputs inputs = {
        .color = {current->view, VK_IMAGE_LAYOUT_GENERAL},
        .previous_color = {previous->view, VK_IMAGE_LAYOUT_GENERAL}, .pre_exposure = 1.0f,
    };
    const vk_gsr2_timing timing = {g_spatial.queries, first_query + 4};
    if (!vk_gsr2_record(g_flow.ctx, cb, slot, &frame, &inputs,
            g_spatial.queries ? &timing : NULL, &result)) return 0;
    if (g_spatial.queries)
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_spatial.queries, first_query + 8);
    if (direct_post) {
        // The slot fence has retired. This descriptor is private to this
        // submission; never rewrite the shared intermediate-image set.
        VkDescriptorSet set=g_spatial.direct_set[slot];
        VkDescriptorImageInfo info={g_spatial.sampler,result.view,result.layout};
        VkWriteDescriptorSet write={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,set,
            0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&info};
        vkUpdateDescriptorSets(V.dev,1,&write,0,NULL);
        // vk_gsr2_record ends with an all-image barrier, covering the
        // history attachment write -> fragment read on this same queue.
        uint32_t w=result.extent.width,h=result.extent.height;
        spatial_constants params={{(float)w,(float)h,(float)w,(float)h},{0,0},sharpness,1.0f};
        barrier(cb,output->texture.img,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        spatial_draw(cb,SP_RCAS,set,output->view,0,0,w,h,params);
        barrier(cb,output->texture.img,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL);
        return 1;
    }
    int full[4] = {0, 0, (int)result.extent.width, (int)result.extent.height};
    barrier(cb, output->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    spatial_blit(cb, result.image, output->texture.img, full, result.extent.width, result.extent.height,
                 0, VK_FILTER_NEAREST);
    barrier(cb, output->texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    return 1;
}
#endif

// Optional display-oriented image for LSFG. Let a larger reconstruction
// complete independently if the display-size allocation cannot be made.
static int spatial_drop_retired_resolve(void) {
    spatial_image *resolve = &g_spatial.image[SP_RESOLVE];
    if (!resolve->texture.img || (resolve->last_use &&
        vkWaitForFences(V.dev, 1, &resolve->last_use, VK_TRUE, 0) != VK_SUCCESS)) return 0;
    spatial_image_drop(resolve);
    g_spatial.resolve_ticket = 0;
    return 1;
}

// Spread the two taps per axis from the original pixel center to +/-0.75
// source pixels at 2:1, then use quarter-footprint offsets beyond 3:1.
// At 2:1 a linear blit only averages the center pair. The wider kernel
// attenuates near-Nyquist edges without sharpening halos or negative lobes.
static float spatial_reduce_offset(uint32_t src, uint32_t dst) {
    if (src <= dst) return 0;
    float r = (float)src / (float)dst;
    float d = r < 2 ? sqrtf((r*r - 1) * (3.0f/16.0f)) : fmaxf(0.75f, 0.25f*r);
    return d / (float)src;
}

// The SP_OUTPUT descriptor follows exactly the lifetime of its allocation.
// Existing last_use fences cover both the resolve and direct presentation.
// Reconstruction writes encoded bytes via UNORM. Sample its sRGB alias for
// linear-light reduction into an sRGB destination, as with a Vulkan blit.
static int spatial_reduce_ready(void) {
    spatial_image *s = &g_spatial.image[SP_OUTPUT];
    if (!(s->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || s->texture.fmt != g_sfmt || s->display_view_failed)
        return 0;
    if (s->display_view) return spatial_pipeline_ready(SP_VIVID);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if ((spatial_features(g_sfmt) & need) != need || !spatial_pipeline_ready(SP_VIVID)) return 0;
    VkImageView view = s->view;
    if (s->view_fmt != g_sfmt) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, s->texture.img,
            VK_IMAGE_VIEW_TYPE_2D, g_sfmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (vkCreateImageView(V.dev, &vi, NULL, &view)) {
            s->display_view_failed = 1;
            return 0;
        }
    }
    VkDescriptorImageInfo info = {g_spatial.sampler, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_spatial.set[SP_OUTPUT],
        0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &info};
    vkUpdateDescriptorSets(V.dev, 1, &write, 0, NULL);
    s->display_view = view;
    return 1;
}

static int spatial_reduce(VkCommandBuffer cb, VkImage dst, VkImageView view, VkImageLayout layout,
                          int x, int y, uint32_t w, uint32_t h, int vivid) {
    const vkimg_t *src = &g_spatial.image[SP_OUTPUT].texture;
    if (!view || !w || !h || w > src->w || h > src->h || (w == src->w && h == src->h) ||
        !spatial_reduce_ready()) return 0;
    spatial_constants c = {{1.0f/w, 1.0f/h, spatial_reduce_offset(src->w,w), spatial_reduce_offset(src->h,h)},
        {(float)x,(float)y}, 0, vivid ? (spatial_unorm_format(g_sfmt) == g_sfmt ? 1.0f : 2.0f) : 0.0f};
    barrier(cb, dst, layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    spatial_draw(cb, SP_VIVID, g_spatial.set[SP_OUTPUT], view, x, y, w, h, c);
    return 1;
}

static spatial_image *spatial_prepare_resolve(uint32_t w, uint32_t h, uint64_t ticket) {
    VkExtent2D extent = g_spatial.resolve_extent;
    if (!extent.width || !extent.height || extent.width > w || extent.height > h ||
        (extent.width == w && extent.height == h)) return NULL;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    spatial_image *resolve = &g_spatial.image[SP_RESOLVE];
    if (spatial_image_matches(resolve, extent.width, extent.height, usage, g_sfmt)) return resolve;
    if (resolve->last_use && vkWaitForFences(V.dev, 1, &resolve->last_use, VK_TRUE, 0) != VK_SUCCESS)
        return NULL;
    if (!dm_recon_shared_allowed(&g_spatial.resolve_retry, g_sfmt, extent.width, extent.height, ticket))
        return NULL;
    int ready = spatial_reduce_ready() && spatial_image_ready(SP_RESOLVE, extent.width, extent.height,
        usage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, g_sfmt);
    if (!ready && !spatial_image_ready(SP_RESOLVE, extent.width, extent.height, usage, g_sfmt)) {
        dm_recon_shared_failed(&g_spatial.resolve_retry, g_sfmt, extent.width, extent.height, ticket);
        return NULL;
    }
    dm_recon_shared_succeeded(&g_spatial.resolve_retry);
    return resolve;
}

static spatial_image *spatial_display_resolved(uint64_t ticket) {
    return ticket && ticket == g_spatial.ticket && ticket == g_spatial.resolve_ticket ?
        &g_spatial.image[SP_RESOLVE] : NULL;
}

// A nonzero ticket identifies a unique rendered game frame. Generated frames
// and overlay-only presents never enter this function. Cached output remains
// readable by LSFG and the presenter until the next reconstruction.
static spatial_image *spatial_reconstruct(vkimg_t *src, const int crop[4], int flip_y,
                                         uint32_t w, uint32_t h, uint64_t ticket,
                                         const vk_reconstruction_input *physical) {
    if (!ticket) return NULL;
    spatial_image *output = &g_spatial.image[SP_OUTPUT];
    if (g_spatial.ticket == ticket) return output;
    // The same real ticket may not record again after bypass or failure.
    // Intra-call fallback still retries through the existing backend labels.
    if (ticket <= g_spatial.attempted_ticket) return NULL;
    g_spatial.attempted_ticket = ticket;
    g_spatial.coordination_deferred_ticket = 0;
    g_spatial.temporal_inapplicable_ticket = 0;
    if (!g_spatial.resolve_extent.width) (void)spatial_drop_retired_resolve();
    g_spatial.report_alloc_attempts = g_spatial.report_allocations = g_spatial.report_alloc_waits = 0;
    g_spatial.report_alloc_wait_ns = g_spatial.report_slot_wait_ns = 0;
    g_spatial.ticket = 0;
    g_spatial.measured_ticket = 0; // no new completed sample until a slot retires
    g_spatial.gpu_ms = 0;
    memset(g_spatial.measured_stage_ms, 0, sizeof g_spatial.measured_stage_ms);
    g_spatial.measured_history_epoch = 0;
    g_spatial.measured_history_reset = 0;
    g_spatial.report_input = (VkExtent2D){crop[2] > 0 ? (uint32_t)crop[2] : 0,
                                         crop[3] > 0 ? (uint32_t)crop[3] : 0};
    g_spatial.report_physical = 0;
    g_spatial.report_image = src->img;
    memcpy(g_spatial.report_crop, crop, sizeof g_spatial.report_crop);
    g_spatial.report_allocated = (VkExtent2D){0};
    g_spatial.report_recorded = 0;
    g_spatial.report_completed_ticket = 0;
    int requested = dm_spatial_mode();
    int sharpness_pct = dm_fsr_sharpness();
    float sharpness = dm_recon_sharpness(sharpness_pct);
    g_spatial.report_sharpness_requested = dm_rcas_saved_strength();
    g_spatial.report_sharpness_applied = (int)spatial_replay_sharpness(g_spatial.replay_flags);
    // A frame that submitted replay GSR 2 already has pre-composition
    // history. Any additional output resize stays spatial.
    int replay_temporal = requested == SP_SGSR2 && (g_spatial.replay_flags & SP_REPLAY_TEMPORAL);
    int wants_flow = requested == SP_SGSR2 && !replay_temporal;
    int mode = requested == SP_SGSR2 ? SP_SGSR1 : requested;
    const char *reason = replay_temporal ? "spatial output resize after replay GSR 2" : NULL;
    if (g_spatial.replay_flags & SP_REPLAY_SHARPENED) sharpness = 0;
#if SP_TEMPORAL
    if (!wants_flow) {
#ifndef SPATIAL_HOST_PROBE
        vk_quality_recovery_temporal_cancel();
#endif
        dm_flow_budget_invalidate(&g_flow.policy);
        g_flow.last_real_ticket = 0;
        g_flow.ticket = 0;
        if (g_flow.ctx) spatial_flow_release();
    }
#endif
    if (mode == SP_NATIVE) {
        if (!sharpness) {
            spatial_report(requested, SP_NATIVE, NULL, ticket);
            return NULL;
        }
        // Sharpen at the original picture size. The final presentation blit
        // keeps the same aspect fitting and display scaling as native mode.
        w = crop[2] > 0 ? (unsigned)crop[2] : 0;
        h = crop[3] > 0 ? (unsigned)crop[3] : 0;
    }
    VkImage image = src->img;
    VkFormat format = src->fmt;
    VkImageLayout layout = src->layout;
    uint32_t sw = src->w, sh = src->h;
    int valid[4];
    if (requested != SP_NATIVE && physical && physical->backing && physical->ticket == ticket && physical->layout == VK_IMAGE_LAYOUT_GENERAL &&
        physical->logical.width == sw && physical->logical.height == sh &&
        physical->format == format) {
        image = physical->backing->image;
        sw = physical->physical.width;
        sh = physical->physical.height;
        valid[0] = physical->valid.offset.x;
        valid[1] = physical->valid.offset.y;
        valid[2] = (int)physical->valid.extent.width;
        valid[3] = (int)physical->valid.extent.height;
        crop = valid;
        flip_y = physical->flip_y;
        g_spatial.report_input = physical->valid.extent;
        g_spatial.report_physical = 1;
        g_spatial.report_image = image;
        memcpy(g_spatial.report_crop, crop, sizeof g_spatial.report_crop);
    } else physical = NULL;
    if (crop[2] <= 0 || crop[3] <= 0 || crop[0] < 0 || crop[1] < 0 ||
        (uint64_t)crop[0] + crop[2] > sw || (uint64_t)crop[1] + crop[3] > sh ||
        !w || !h) {
#if SP_TEMPORAL
        dm_flow_budget_invalidate(&g_flow.policy);
        g_flow.ticket = 0;
#endif
#if SP_TEMPORAL && !defined(SPATIAL_HOST_PROBE)
        vk_quality_recovery_temporal_cancel();
#endif
        spatial_report(requested, SP_NATIVE, "invalid source crop or output extent", ticket);
        return NULL;
    }
    const int native_grid = w == (uint32_t)crop[2] && h == (uint32_t)crop[3];
    const int implicit_downsample = !native_grid && !g_spatial.explicit_target &&
        w <= (uint32_t)crop[2] && h <= (uint32_t)crop[3];
    const int temporal_inapplicable = wants_flow && w <= (uint32_t)crop[2] && h <= (uint32_t)crop[3];
    if (w <= (uint32_t)crop[2] && h <= (uint32_t)crop[3]) {
#if SP_TEMPORAL
        dm_flow_budget_invalidate(&g_flow.policy);
        g_flow.ticket = 0;
        // Geometry-only bypasses never reach temporal admission below.
        // On critical memory, still release any fully retired graph.
        if (g_flow.ctx && (g_spatial.flow_pressure & DM_FLOW_PRESSURE_CRITICAL))
            spatial_flow_release();
#endif
#if SP_TEMPORAL && !defined(SPATIAL_HOST_PROBE)
        if (wants_flow) vk_quality_recovery_temporal_cancel();
#endif
        wants_flow = 0;
        mode = SP_BILINEAR;
        if (dm_recon_non_enlarging_bypass(native_grid, g_spatial.explicit_target, sharpness)) {
            if (temporal_inapplicable) g_spatial.temporal_inapplicable_ticket = ticket;
            spatial_report(requested, SP_NATIVE, native_grid ?
                "native 1:1 presentation input" : "presentation input does not require enlargement", ticket);
            return NULL;
        }
        reason = native_grid ? "native-size sharpening" : implicit_downsample ?
            "display-size sharpening" : "explicit output downsampling";
    }
    if (ticket < g_spatial.retry_after || !spatial_commands_ready()) {
#if SP_TEMPORAL && !defined(SPATIAL_HOST_PROBE)
        if (wants_flow) vk_quality_recovery_temporal_cancel();
#endif
        spatial_report(requested, SP_NATIVE, "reconstruction resources unavailable", ticket);
        return NULL;
    }

    VkFormat sample_fmt = spatial_unorm_format(g_sfmt);
    VkFormatFeatureFlags src_features = spatial_features(format);
    VkFormatFeatureFlags dst_features = spatial_features(g_sfmt);
    VkFormatFeatureFlags raster_features = spatial_features(sample_fmt);
    VkFormatFeatureFlags sampling = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    uint32_t iw = (uint32_t)crop[2], ih = (uint32_t)crop[3];
    int flow = 0, disable_post = 0, reclaimed_optional = 0;
#if SP_TEMPORAL && !defined(SPATIAL_HOST_PROBE)
    int recovery_reserved = 0;
#endif
    unsigned slot = g_spatial.slot % SP_SLOTS;
    VkFence fence = g_spatial.fence[slot];
    VkCommandBuffer cb = g_spatial.cb[slot];
#if SP_TEMPORAL
    if (wants_flow) {
        // Actual source tickets, not successful temporal tickets, define a gap.
        // Failed or spatial fallback frames must not restart the overload policy.
        if (g_flow.last_real_ticket && ticket - g_flow.last_real_ticket != 1) {
#ifndef SPATIAL_HOST_PROBE
            vk_quality_recovery_temporal_cancel();
#endif
            dm_flow_budget_source_reset(&g_flow.policy,DM_RECON_SOURCE_GAP);
            g_flow.ticket = 0;
        }
        g_flow.last_real_ticket = ticket;
        dm_flow_workload key = {.iw=iw, .ih=ih, .ow=w, .oh=h,
            .cadence_us=g_spatial.flow_cadence_us, .source_format=(uint32_t)format,
            .output_format=(uint32_t)g_sfmt, .crop_x=crop[0], .crop_y=crop[1],
            .flip_y=flip_y, .physical=physical != NULL,
            .sharpen=sharpness > 0};
        uint64_t generation = g_flow.policy.generation;
        dm_flow_budget_set_workload(&g_flow.policy, &key);
        if (generation != g_flow.policy.generation) {
#ifndef SPATIAL_HOST_PROBE
            vk_quality_recovery_temporal_cancel();
#endif
            g_flow.retry_after = 0;
            g_flow.resource_failures = g_flow.resource_streak = 0;
        }
    }
#endif
    // Reconstruction is optional. Never make a real source wait for an
    // occupied command slot. Its fence still owns the previous descriptors,
    // images and query records, and the cursor stays on that slot.
    VkResult slot_result=spatial_wait(fence, &g_spatial.report_slot_wait_ns, 0);
    if (slot_result==VK_TIMEOUT) {
#if SP_TEMPORAL
        g_flow.ticket=0;
        g_flow.resource_streak=0;
#ifndef SPATIAL_HOST_PROBE
        if (wants_flow) vk_quality_recovery_temporal_cancel();
#endif
#endif
        spatial_report(requested, SP_NATIVE, "reconstruction GPU slot busy", ticket);
        goto recovery_failed;
    }
    if (slot_result!=VK_SUCCESS) goto submit_error;
    spatial_forget_fence(fence);
    spatial_release_source(slot);
    g_spatial.report_completed_ticket = g_spatial.completion_ticket[slot];
    g_spatial.completion_ticket[slot] = 0;
    spatial_retire_timing(slot, ticket);
#if SP_TEMPORAL
    int critical_block = wants_flow && dm_flow_budget_block_critical(&g_flow.policy, ticket,
        g_spatial.flow_pressure & DM_FLOW_PRESSURE_CRITICAL);
    if (wants_flow && !critical_block)
        dm_flow_budget_pressure(&g_flow.policy, ticket, dm_flow_quality_pressure(g_spatial.flow_pressure));
    if (critical_block && g_flow.ctx) {
        // Zero-timeout retirement probes only. Retain the overload cooldown,
        // but do not keep idle optional images while memory is critical.
        spatial_flow_release();
        if (!g_flow.ctx) {
            dm_flow_budget_retire_samples(&g_flow.policy);
            g_flow.resource_streak=0;
        }
    }
    // Test the cooldown without clearing it. Only a successfully submitted
    // temporal frame can consume the recovery opportunity.
    int recovery_due = wants_flow && dm_flow_budget_recovery_due(&g_flow.policy,ticket);
    int budget_allows = wants_flow && !critical_block && g_flow.policy.valid &&
        (!g_flow.policy.retry_after || recovery_due);
    int capable = (g_spatial.queries || g_spatial.flow_budget_ms == 0.0f) &&
        (src_features & VK_FORMAT_FEATURE_BLIT_SRC_BIT) &&
        (dst_features & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && ticket >= g_flow.retry_after;
    int recovery_allows=1;
#ifndef SPATIAL_HOST_PROBE
    if (budget_allows && capable && recovery_due)
        recovery_allows = recovery_reserved = vk_quality_recovery_temporal_begin();
    else if (wants_flow)
        vk_quality_recovery_temporal_cancel();
#endif
    flow = budget_allows && capable && recovery_allows &&
        spatial_flow_ready(iw, ih, w, h, format, crop, flip_y, physical != NULL, ticket);
#if !defined(SPATIAL_HOST_PROBE)
    if (recovery_reserved && !flow) {
        vk_quality_recovery_temporal_finish(0);
        recovery_reserved = 0;
    }
#endif
    if (flow) {
        mode = SP_SGSR2;
        reason = "image-driven motion";
    } else if (wants_flow) {
        if (critical_block) reason = "temporal critical memory pressure";
        else if (!recovery_allows) reason="temporal recovery deferred by competing quality probe";
        else if (!budget_allows) reason = "temporal sustained overload cooldown";
        else if (!g_spatial.queries && g_spatial.flow_budget_ms > 0.0f)
            reason = "temporal timing capability unavailable";
        else reason = "temporal resources or geometry unavailable";
    }
#endif
select_spatial_bilinear:;
#if SP_TEMPORAL
select_backend:;
#endif
    int rcas = !flow && (mode == SP_FSR1 || mode == SP_SGSR1) && sharpness > 0.001f;
    int first_pass = mode == SP_FSR1 ? SP_EASU : SP_GSR1;
    if (!flow && mode != SP_BILINEAR &&
        (iw < 16 || ih < 16 || (raster_features & sampling) != sampling ||
         !(raster_features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) ||
         !spatial_pipeline_ready(first_pass))) {
        mode = SP_BILINEAR;
        reason = "spatial shader unavailable";
    }
    if (rcas &&
        (ticket < g_spatial.rcas_retry_after || !spatial_pipeline_ready(SP_RCAS))) {
        rcas = 0;
        if (!reason) reason = "output sharpening unavailable";
    }
    if (!(src_features & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
        (dst_features & (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) !=
        (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT) ||
        (mode == SP_BILINEAR && !((crop[0] || crop[1] || iw != sw || ih != sh
            ? dst_features : src_features) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))) {
        spatial_report(requested, SP_NATIVE, "image format cannot be reconstructed", ticket);
        goto recovery_failed;
    }

    spatial_image *stage = &g_spatial.image[SP_SOURCE];
    spatial_image *intermediate = &g_spatial.image[SP_INTERMEDIATE];
    int raster = !flow && mode != SP_BILINEAR;
    int isolated = crop[0] || crop[1] || iw != sw || ih != sh;
    // A matching encoded view can feed the raster filters directly. Cropped,
    // flipped and incompatible encodings still use a physical-size staging
    // image to preserve clamp, orientation and color behavior.
    // Blitting to a different swapchain encoding would convert the values
    // before filtering. Direct sampling is equivalent only in the same encoding.
    VkImageView direct_view = VK_NULL_HANDLE;
    VkDescriptorSet *source_set = &g_spatial.direct_set[slot];
    if (raster && !isolated && !flip_y && format == g_sfmt && format == sample_fmt &&
        (src_features & sampling) == sampling) {
        if (physical && physical->sampled) {
            if (!*source_set) {
                VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL,
                    g_spatial.pool, 1, &g_spatial.dsl};
                if (vkAllocateDescriptorSets(V.dev, &ai, source_set) == VK_SUCCESS)
                    direct_view = physical->sampled;
            } else direct_view = physical->sampled;
        }
#if !defined(SPATIAL_HOST_PROBE) || defined(NATIVE_RCAS_HOST_PROBE)
        else if (!physical) direct_view = spatial_native_sample_view(src, sample_fmt, src_features, slot);
#endif
    }
    int direct = direct_view != VK_NULL_HANDLE;
    int stage_needed = !flow && ((raster && !direct) || isolated);
    VkImageUsageFlags stage_usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        (raster ? VK_IMAGE_USAGE_SAMPLED_BIT : VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    rcas = raster && rcas;
    // Bilinear and temporal reconstruction share the same optional RCAS output
    // pass. Never sharpen the temporal history or feed RCAS back into motion.
    VkImageView native_view = VK_NULL_HANDLE;
#if !defined(SPATIAL_HOST_PROBE) || defined(NATIVE_RCAS_HOST_PROBE)
    if (!flow && mode == SP_BILINEAR && native_grid && !physical && !isolated && !flip_y &&
        sharpness > 0.001f && !disable_post && ticket >= g_spatial.rcas_retry_after &&
        (raster_features & sampling) == sampling &&
        (raster_features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) && spatial_pipeline_ready(SP_RCAS))
        native_view = spatial_native_sample_view(src, sample_fmt, src_features, slot);
#endif
    int wants_post = (mode == SP_BILINEAR || flow) && sharpness > 0.001f;
    int post = wants_post && !disable_post && ticket >= g_spatial.rcas_retry_after &&
        (raster_features & sampling) == sampling &&
        (raster_features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) &&
        spatial_pipeline_ready(SP_RCAS);
    if (wants_post && !post && !reason) reason = "output sharpening unavailable";
    // Without RCAS, a native-size or implicit downsample pass adds no value
    // over the existing presentation blit. Avoid allocating optional images.
    if ((native_grid || implicit_downsample) && !post) {
        if (wants_post && !disable_post && ticket >= g_spatial.rcas_retry_after)
            g_spatial.rcas_retry_after = dm_recon_resource_retry(g_spatial.rcas_retry_after, ticket);
        if (temporal_inapplicable) g_spatial.temporal_inapplicable_ticket = ticket;
        spatial_report(requested, SP_NATIVE, native_grid ? "native-size sharpening unavailable" :
            "display-size sharpening unavailable", ticket);
        goto recovery_failed;
    }
    int native_direct = post && native_view;
    int direct_post = post && (native_direct || (flow && spatial_flow_rcas_ready(slot)));
    int raster_output = raster || post;
    VkImageUsageFlags out_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        (raster_output ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    // Prefer one output with transfer and raster usage and an encoded UNORM view.
    // Some drivers reject this combination; retain the old narrower allocation.
    VkImageUsageFlags shared_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (g_spatial.supersampling) shared_usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    // A DeX resize can turn a previously 1:1 output into a supersampled
    // source without changing its size. Upgrade once, only after retirement.
    VkFormat out_view = raster_output ? sample_fmt : g_sfmt;
    g_spatial.image_reclaim_pending = 0;
    int output_ready = spatial_image_matches(output, w, h, out_usage, out_view) ||
        spatial_image_matches(output, w, h, shared_usage, sample_fmt);
    if (output_ready && g_spatial.supersampling && !output->display_view_failed &&
        !(output->usage & VK_IMAGE_USAGE_SAMPLED_BIT) &&
        (!output->last_use || !spatial_wait(output->last_use, &g_spatial.report_alloc_wait_ns, 0)))
        output_ready = 0;
    if (!output_ready && dm_recon_shared_allowed(&g_spatial.shared_output_retry,
            (uint32_t)g_sfmt, w, h, ticket) &&
        (raster_features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
        output_ready = spatial_image_ready(SP_OUTPUT, w, h, shared_usage, sample_fmt);
        if (output_ready) dm_recon_shared_succeeded(&g_spatial.shared_output_retry);
        else if (!g_spatial.image_reclaim_pending)
            dm_recon_shared_failed(&g_spatial.shared_output_retry, (uint32_t)g_sfmt, w, h, ticket);
    }
    if (!output_ready && !g_spatial.image_reclaim_pending) {
        output_ready = spatial_image_ready(SP_OUTPUT, w, h, out_usage, out_view);
        // Keep a working transfer-only fallback instead of reallocating
        // it every frame on a driver that rejects combined image usage.
        if (output_ready && g_spatial.supersampling) output->display_view_failed = 1;
    }
    g_spatial.report_allocated = output_ready ?
        (VkExtent2D){output->texture.w, output->texture.h} : (VkExtent2D){0};
    int base_ready = output_ready && (!stage_needed ||
        spatial_image_ready(SP_SOURCE, iw, ih, stage_usage, raster ? sample_fmt : g_sfmt));
    if (g_spatial.image_reclaim_pending) {
        spatial_report(requested, SP_NATIVE, "previous reconstruction image still in flight", ticket);
        goto recovery_failed;
    }
    // A cached optional image may have consumed the budget for mandatory
    // output/source storage. Retire it once before degrading the base filter.
    if (!base_ready && spatial_drop_retired_resolve()) goto select_spatial_bilinear;
    if (!base_ready && !reclaimed_optional && intermediate->texture.img) {
        reclaimed_optional = 1;
        if (!intermediate->last_use || !spatial_wait(intermediate->last_use, &g_spatial.report_alloc_wait_ns, 0)) {
            if (intermediate->last_use) g_spatial.report_alloc_waits++;
            spatial_image_drop(intermediate);
            goto select_spatial_bilinear;
        }
    }
    if (!base_ready && post) {
        disable_post = 1;
        g_spatial.rcas_retry_after = dm_recon_resource_retry(g_spatial.rcas_retry_after, ticket);
        if (!reason) reason = "output sharpening unavailable";
        goto select_spatial_bilinear; // same backend, without optional sharpening
    }
    if (!base_ready) {
#if SP_TEMPORAL
        if (flow) {
            spatial_flow_defer(ticket);
            flow = 0;
            mode = SP_SGSR1;
            reason = "temporal output allocation unavailable";
            goto select_backend;
        }
#endif
        if (mode != SP_BILINEAR) {
            mode = SP_BILINEAR;
            reason = "spatial image allocation unavailable";
            goto select_spatial_bilinear;
        }
        g_spatial.retry_after = dm_recon_resource_retry(g_spatial.retry_after, ticket);
        spatial_report(requested, SP_NATIVE, "image allocation unavailable", ticket);
        goto recovery_failed;
    }
    // Base images have priority. A failed optional post pass must not
    // discard the selected reconstruction algorithm or temporal history.
    if (post && !direct_post && !spatial_image_ready(SP_INTERMEDIATE, w, h,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, sample_fmt)) {
        disable_post = 1;
        g_spatial.rcas_retry_after = dm_recon_resource_retry(g_spatial.rcas_retry_after, ticket);
        if (flow) reason = "image-driven motion; output sharpening unavailable";
        else if (!reason) reason = "output sharpening unavailable";
        goto select_spatial_bilinear;
    }
    if (rcas && !spatial_image_ready(SP_INTERMEDIATE, w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_SAMPLED_BIT, sample_fmt)) {
        rcas = 0;
        g_spatial.rcas_retry_after = dm_recon_resource_retry(g_spatial.rcas_retry_after, ticket);
        if (!reason) reason = "output sharpening unavailable";
    }

    if (direct || native_direct) {
        VkDescriptorImageInfo info = {g_spatial.sampler, native_direct ? native_view : direct_view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, *source_set,
            0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &info};
        vkUpdateDescriptorSets(V.dev, 1, &write, 0, NULL);
    }
    spatial_image *resolve = (dst_features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ?
        spatial_prepare_resolve(w, h, ticket) : NULL;
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vkBeginCommandBuffer(cb, &begin)) goto submit_error;
    vk_img_barrier_all(cb);
    if (g_spatial.queries) {
        vkCmdResetQueryPool(cb, g_spatial.queries, SP_QUERY_STRIDE * slot, SP_QUERY_STRIDE);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_spatial.queries, SP_QUERY_STRIDE * slot);
    }
    if (layout == VK_IMAGE_LAYOUT_UNDEFINED)
        barrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);

    if (stage_needed) {
        barrier(cb, stage->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        spatial_blit(cb, image, stage->texture.img, crop, iw, ih, flip_y, VK_FILTER_NEAREST);
        barrier(cb, stage->texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                raster ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL);
    }
#if SP_TEMPORAL
    if (flow) {
        if (!spatial_flow_record(cb, slot, image, crop, flip_y, ticket,
                post && !direct_post ? intermediate : output, direct_post, sharpness)) {
            // Nothing has been submitted; abandon the command buffer and the
            // pending temporal transaction before trying the same real frame.
            vk_gsr2_commit(g_flow.ctx, 0);
            spatial_flow_defer(ticket);
            if (vkEndCommandBuffer(cb) || vkResetCommandBuffer(cb, 0)) goto submit_error;
            flow = 0;
            mode = SP_SGSR1;
            reason = "temporal recording rejected; spatial fallback";
            goto select_backend;
        }
    } else
#endif
    if (native_direct) {
        spatial_constants params = {{(float)w, (float)h, (float)w, (float)h}, {0, 0}, sharpness, 0};
        barrier(cb, output->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        spatial_draw(cb, SP_RCAS, *source_set, output->view, 0, 0, w, h, params);
        barrier(cb, output->texture.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    } else if (raster) {
        spatial_constants params = {{(float)iw, (float)ih, (float)w, (float)h}, {0, 0},
            first_pass == SP_GSR1 ? 0.5f : 0.0f, 0};
        spatial_image *first = rcas ? intermediate : output;
        barrier(cb, first->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        spatial_draw(cb, first_pass, direct ? *source_set : g_spatial.set[SP_SOURCE], first->view, 0, 0, w, h, params);
        if (rcas) {
            barrier(cb, first->texture.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            barrier(cb, output->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            params.sharpness = sharpness;
            spatial_draw(cb, SP_RCAS, g_spatial.set[SP_INTERMEDIATE], output->view, 0, 0, w, h, params);
        }
        barrier(cb, output->texture.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    } else {
        spatial_image *first = post ? intermediate : output;
        barrier(cb, first->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        // Vulkan may filter outside a blit's crop offsets. When cropped, scale
        // the isolated source so taps clamp to the picture and avoid guard pixels.
        int full[4] = {0, 0, (int)iw, (int)ih};
        spatial_blit(cb, isolated ? stage->texture.img : image, first->texture.img,
                     isolated ? full : crop, w, h, isolated ? 0 : flip_y, VK_FILTER_LINEAR);
        barrier(cb, first->texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    }
    if (post && !direct_post) {
        spatial_constants params = {{(float)w, (float)h, (float)w, (float)h}, {0, 0}, sharpness, 0};
        barrier(cb, intermediate->texture.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier(cb, output->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        spatial_draw(cb, SP_RCAS, g_spatial.set[SP_INTERMEDIATE], output->view, 0, 0, w, h, params);
        barrier(cb, output->texture.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    }
    if (resolve && spatial_reduce(cb, resolve->texture.img, resolve->view, VK_IMAGE_LAYOUT_UNDEFINED,
                                  0, 0, resolve->texture.w, resolve->texture.h, 0)) {
        barrier(cb, resolve->texture.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    } else if (resolve) {
        const int full[4] = {0, 0, (int)w, (int)h};
        barrier(cb, resolve->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        spatial_blit(cb, output->texture.img, resolve->texture.img, full,
                     resolve->texture.w, resolve->texture.h, 0, VK_FILTER_LINEAR);
        barrier(cb, resolve->texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    }
    // A display-sized resolve is part of reconstruction work. Include it
    // in both the total and the temporal output-stage budget.
    if (g_spatial.queries) {
        if (flow) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_spatial.queries, SP_QUERY_STRIDE * slot + 9);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_spatial.queries, SP_QUERY_STRIDE * slot + 1);
    }
    if (vkEndCommandBuffer(cb)) goto submit_error;
    g_spatial.report_recorded = 1;
    if (vkResetFences(V.dev, 1, &fence)) goto submit_error;
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb};
    extern pthread_mutex_t g_vk_queue_mu;
    pthread_mutex_lock(&g_vk_queue_mu);
    VkResult r = vkQueueSubmit(V.q, 1, &submit, fence);
    pthread_mutex_unlock(&g_vk_queue_mu);
    if (r) goto submit_error;

#if SP_TEMPORAL
    if (flow) (void)dm_flow_budget_allow(&g_flow.policy, ticket);
#ifndef SPATIAL_HOST_PROBE
    if (recovery_reserved) vk_quality_recovery_temporal_finish(flow);
#endif
    g_flow.budget_ms[slot] = flow ? g_spatial.flow_budget_ms : 0.0f;
    g_flow.query_generation[slot] = flow ? g_flow.policy.generation : 0;
    if (!flow) { g_flow.ticket = 0; g_flow.resource_streak = 0; }
    if (flow) {
        g_spatial.query_history_epoch[slot] = g_flow.pending_epoch;
        g_spatial.query_history_reset[slot] = g_flow.pending_epoch != g_flow.history_epoch;
        vk_gsr2_commit(g_flow.ctx, 1);
        g_flow.history_epoch = g_flow.pending_epoch;
        if (g_flow.resource_failures && ++g_flow.resource_streak >= 60)
            g_flow.resource_failures = g_flow.resource_streak = 0;
        g_flow.next ^= 1;
        g_flow.ticket = ticket;
        g_flow.fence = fence;
        for (unsigned i = SP_FLOW0; i <= SP_FLOW1; ++i) g_spatial.image[i].last_use = fence;
    }
#endif
    if (physical) {
        atomic_fetch_add(&physical->backing->refs, 1);
        g_spatial.source[slot] = physical->backing;
        g_spatial.live_sources |= 1u << slot;
        if (ticket % 120 == 0 && vk_pass_dump_user_active())
            VKLOG("[upscale] real frame %llu physical %ux%u, logical %ux%u, output %ux%u%s",
                  (unsigned long long)ticket, iw, ih, physical->logical.width, physical->logical.height,
                  w, h, stage_needed ? " (physical-size staging)" : "");
    } else {
        src->layout = VK_IMAGE_LAYOUT_GENERAL;
#if !defined(SPATIAL_HOST_PROBE) || defined(NATIVE_RCAS_HOST_PROBE)
        if (src->present_backing) {
            vk_native_present_retain(src->present_backing);
            g_spatial.source[slot]=src->present_backing;
            g_spatial.live_sources|=1u<<slot;
        }
#endif
    }
    if (native_grid && post && !flow && vk_pass_dump_user_active()) {
        uint64_t bytes = 0;
        for (unsigned i=0;i<SP_IMAGE_COUNT;++i) bytes += g_spatial.image[i].bytes;
        VKLOG("[perf] NATIVE_RCAS source=%llu path=%s w=%u h=%u strength=%u source_stage=%d alloc_attempts=%u allocations=%u spatial_bytes=%llu",
              (unsigned long long)ticket, native_direct ? "direct" : "staged", w, h,
              (unsigned)(sharpness * 100.0f + 0.5f), stage_needed,
              g_spatial.report_alloc_attempts, g_spatial.report_allocations, (unsigned long long)bytes);
    }
    if (stage_needed) stage->last_use = fence;
    if (rcas || (post && !direct_post)) intermediate->last_use = fence;
    output->last_use = fence;
    g_spatial.resolve_ticket = resolve ? ticket : 0;
    if (resolve) resolve->last_use = fence;
    // Effective sharpening is part of LSFG's source contract. A strength
    // change resets history once on the next real frame.
    if (native_grid) mode = SP_NATIVE;
    unsigned output_sharpness = (rcas || post) ?
        (unsigned)(sharpness * 100.0f + 0.5f) : 0;
    if (temporal_inapplicable && (!sharpness || output_sharpness) &&
        !g_spatial.report_alloc_attempts && !g_spatial.report_alloc_waits)
        g_spatial.temporal_inapplicable_ticket = ticket;
    if (!(g_spatial.replay_flags & SP_REPLAY_SHARPENED))
        g_spatial.report_sharpness_applied = (int)output_sharpness;
    // The mip pass can sample the same UNORM view as RCAS. A direct
    // temporal resolve has no separately retained pre-sharpening image.
    g_spatial.motion_view = native_direct ? native_view :
        (rcas || (post && !direct_post)) ? intermediate->view : VK_NULL_HANDLE;
    g_spatial.motion_native = native_direct;
    g_spatial.encoding = (unsigned)mode * 128u + output_sharpness;
    g_spatial.ticket = ticket;
    g_spatial.slot++;
    g_spatial.query_ticket[slot] = ticket;
    g_spatial.completion_ticket[slot] = ticket;
    g_spatial.query_mode[slot] = mode;
    g_spatial.query_input[slot] = (VkExtent2D){iw, ih};
    g_spatial.query_output[slot] = (VkExtent2D){w, h};
    g_spatial.query_budget[slot] = flow ? g_spatial.flow_budget_ms : 0.0f;
    g_spatial.query_cadence[slot] = g_spatial.flow_cadence_us;
    g_spatial.query_epoch[slot] = 0;
#if SP_TEMPORAL
    if (flow) g_spatial.query_epoch[slot] = g_flow.policy.generation;
#endif
    // Publish a coordination-only deferral only after the fallback has
    // actually submitted, using already-resident images. Allocation/wait
    // activity or missing requested sharpening remains a conservative veto.
#if SP_TEMPORAL
    if (!recovery_allows && mode==SP_SGSR1 && !g_spatial.report_alloc_attempts &&
        !g_spatial.report_alloc_waits && (!sharpness || rcas))
        g_spatial.coordination_deferred_ticket = ticket;
#endif
    spatial_report(requested, mode, reason, ticket);
    return output;

submit_error:
#if SP_TEMPORAL
    if (flow) vk_gsr2_commit(g_flow.ctx, 0);
#endif
#if SP_TEMPORAL && !defined(SPATIAL_HOST_PROBE)
    if (!recovery_reserved && wants_flow) vk_quality_recovery_temporal_cancel();
#endif
    g_spatial.submit_failed = 1;
    spatial_report(requested, SP_NATIVE, "reconstruction submission failed", ticket);
recovery_failed:
#if SP_TEMPORAL && !defined(SPATIAL_HOST_PROBE)
    if (recovery_reserved) vk_quality_recovery_temporal_finish(0);
#endif
    return NULL;
}

static void spatial_prepare_present_target(VkCommandBuffer cb, VkImage image,
                                           VkExtent2D picture, VkExtent2D surface) {
    barrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (picture.width == surface.width && picture.height == surface.height) return;

    const VkImageSubresourceRange color = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue black = {{0, 0, 0, 1}};
    vkCmdClearColorImage(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &color);
    // The picture transfer overwrites part of the letterbox clear.
    VkImageMemoryBarrier cleared = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = color,
    };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &cleared);
}

static int vivid_record(VkCommandBuffer cb, VkImage src, const int crop[4], int flip_y,
                        VkImage tgt, VkImageView view, int dx, int dy, uint32_t dw, uint32_t dh) {
    if (!spatial_pipeline_ready(SP_VIVID) ||
        !spatial_image_ready(SP_DISPLAY, dw, dh, VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                             VK_IMAGE_USAGE_SAMPLED_BIT, g_sfmt)) return 0;
    spatial_image *stage = &g_spatial.image[SP_DISPLAY];
    barrier(cb, stage->texture.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    spatial_blit(cb, src, stage->texture.img, crop, dw, dh, flip_y, VK_FILTER_LINEAR);
    barrier(cb, stage->texture.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(cb, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    int srgb = spatial_unorm_format(g_sfmt) != g_sfmt;
    spatial_constants params = {{0}, {(float)dx, (float)dy}, 0, srgb ? 2.0f : 1.0f};
    spatial_draw(cb, SP_VIVID, g_spatial.set[SP_DISPLAY], view, dx, dy, dw, dh, params);
    return 1;
}
