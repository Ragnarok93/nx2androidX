// Android port: the Vulkan backend behind the replay interface of nvn_mtl.h (what nvn_mtl.m implements on Metal).
// Files: gfx_vk_core.c (device, memory pools, submissions, completion), gfx_vk_tex.c (formats, textures, samplers, registration tables),
// gfx_vk_shader.c (shader bundle, modules, layouts), gfx_vk_exec.c (command replay: passes, pipelines, descriptors, draws, copies), gfx_vk_present.c (window, swapchain).
// Version 1 is correct-first: whole-pipeline barriers between passes, full pipelines with a small dynamic state set, descriptor sets per draw.
#pragma once
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/hardware_buffer.h>
#include <android/native_window.h>
// The NDK umbrella includes its own older core by relative path. Select
// the bundled core first for EXT_present_timing, then the NDK Android ABI.
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include "dm.h"
#include "nvn_obj.h"
#include "nvn_mtl.h"
#include "gfx_vk_resolution_draw.h"
#include "gfx_vk_resolution_view.h"
#include "gfx_vk_fg_pressure.h"

#define VKLOG(...) LOG("[vk] " __VA_ARGS__)
#define VKRED_ONCE(id, ...) do { static int once_##id; if (!once_##id++) LOG("[RED] [vk] " __VA_ARGS__); } while (0)
#define VKCHK(x) do { VkResult r_ = (x); if (r_ < 0) die("[vk] %s failed: %d", #x, r_); } while (0)

// ---- Vulkan entry points (loaded from libvulkan.so) ----
#define VK_FNS(X) \
    X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceMemoryProperties2) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR) \
    X(vkCreateAndroidSurfaceKHR) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR)
#define VK_DEV_FNS(X) \
    X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkBindImageMemory) X(vkGetBufferMemoryRequirements) \
    X(vkGetImageMemoryRequirements) X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) X(vkMapMemory) X(vkUnmapMemory) X(vkFlushMappedMemoryRanges) X(vkInvalidateMappedMemoryRanges) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkResetCommandPool) X(vkResetCommandBuffer) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkDeviceWaitIdle) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkWaitSemaphores) X(vkGetSemaphoreCounterValue) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkDestroyFence) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdFillBuffer) X(vkCmdUpdateBuffer) \
    X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdClearAttachments) X(vkCmdResolveImage) \
    X(vkCreateRenderPass) X(vkCreateRenderPass2) X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) \
    X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilReference) X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) \
    X(vkCmdSetDepthBias) X(vkCmdSetDepthBounds) X(vkCmdSetLineWidth) X(vkCmdDraw) X(vkCmdPushConstants) X(vkCmdDrawIndexed) X(vkCmdDrawIndirect) X(vkCmdDrawIndexedIndirect) X(vkCmdDispatch) X(vkCmdDispatchIndirect) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateComputePipelines) X(vkCreatePipelineCache) \
    X(vkGetPipelineCacheData) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateBufferView) X(vkDestroyBufferView) X(vkGetAndroidHardwareBufferPropertiesANDROID) \
    X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) \
    X(vkCmdBindTransformFeedbackBuffersEXT) X(vkCmdBeginTransformFeedbackEXT) X(vkCmdEndTransformFeedbackEXT) X(vkCmdDrawIndirectByteCountEXT) X(vkCmdDrawIndirectCount) X(vkCmdDrawIndexedIndirectCount) \
    X(vkGetRefreshCycleDurationGOOGLE) X(vkGetPastPresentationTimingGOOGLE)
#define VK_DECL(f) extern PFN_##f f;
VK_FNS(VK_DECL) VK_DEV_FNS(VK_DECL)

// ---- device ----
typedef struct {
    VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; uint32_t qf, timestamp_bits;
    VkPhysicalDeviceProperties props; VkPhysicalDeviceMemoryProperties mem;
    VkPipelineCache pcache;
    int driver_id;
    int pipeline_cache_control;
    unsigned bc_cpu_mask; // selected guest BC families; immutable after device setup
    int radv_bc4_bc3_requested; // startup input for native BC4 UNORM backing negotiation
    int has_memory_budget;
    int has_sample_rate; // enabled sampleRateShading feature, required for SPIR-V SampleId
    int has_bc, has_astc, has_gs, has_depth_clip_ctl, has_custom_border, has_robust2, has_xfb, has_imageless, has_dtiming, has_dynrender, has_timeline, has_draw_count;
    PFN_vkGetSwapchainTimingPropertiesEXT get_swapchain_timing; // optional, independent of GOOGLE_display_timing
    VkPhysicalDeviceTexelBufferAlignmentProperties texel_alignment;
    int has_depth_bounds;
    int has_independent_blend;
    int has_dual_src_blend; // enabled dualSrcBlend feature
    int has_packed_rgba4, has_packed_rgb5;
    int has_vertex_layer; // enabled Vulkan 1.2 shaderOutputLayer feature
    int has_divisor;       // vertexAttributeInstanceRateDivisor (VK_EXT_vertex_attribute_divisor or the KHR one): streams stepping per N instances (build_pipeline)
    float max_aniso;
    // subgroups (vk_init): VkPhysicalDeviceSubgroupProperties' size, stages, operations and quadOperationsInAllStages; VkPhysicalDeviceSubgroupSizeControlProperties'
    // range and maxComputeWorkgroupSubgroups; DM_VK_SUBGROUP_PIN's required size (sg_pin) and the stages it is given to (vk_sg_pin)
    uint32_t sg_size, sg_stages, sg_ops, sg_quad_all, sg_min, sg_max, sg_maxwgs, sg_pin_stages; VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_pin;
} vkdev_t;
extern vkdev_t V;
const void *vk_sg_pin(VkShaderStageFlagBits stage, const uint32_t *local);   // DM_VK_SUBGROUP_PIN: a game pipeline stage's pNext, NULL when the driver picks its size (local: a compute shader's workgroup size)
// gfx_vk_subgroup.c (no Vulkan): the module as subgroups of one invocation when it uses a subgroup class not in ops (its stage's; 0 when the device has none there).
// NULL when there is nothing the stage lacks (why empty) or it uses something not covered (why names it); the module then stays as it is
uint32_t *spv_one_lane(const uint32_t *w, uint32_t nw, uint32_t ops, uint32_t *onw, char *why, size_t nwhy);
uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid);
int vk_quality_recovery_try(unsigned hold_ms);
int vk_quality_recovery_temporal_begin(void);
void vk_quality_recovery_temporal_finish(int submitted);
int vk_quality_recovery_staged_begin(void);
void vk_quality_recovery_staged_finish(void);
int vk_quality_recovery_fg_begin(void);
void vk_quality_recovery_fg_cancel(void);
void vk_quality_recovery_temporal_cancel(void);
void vk_quality_recovery_hold(unsigned hold_ms);
void vk_quality_recovery_fg_busy(int busy); // present-owner graph transition state
dm_fg_pressure_report vk_fg_pressure_snapshot(void);
dm_fg_heap_snapshot vk_fg_heap_snapshot(void);
dm_fg_heap_snapshot vk_fg_heap_refresh(void); // background construction only
uint64_t vk_fg_transition_cap(int upward); // fresh pressure snapshot; zero vetoes allocation
void vk_replay_work_boundary(uint64_t ticket,int replay);
void vk_replay_work_cpu_boundary(uint64_t ticket,uint64_t cpu_ns,int known,uint64_t active_cpu_ns,int active_known);
int vk_replay_cpu_source_take(uint64_t epoch,uint64_t *ns); // serialized replay owner
int vk_replay_source_active_cpu_ns(uint64_t ticket,uint64_t *ns); // independent CPU clock validity
unsigned vk_replay_source_load_us(uint64_t ticket,uint32_t *cpu,uint32_t *gpu); // independent known bits
double vk_replay_source_ms(uint64_t ticket); // closed, timed submission-group spans or -1
uint64_t vk_replay_current_source(void); // replay-owner backend source, not guest diagnostics
double vk_source_budget_ms(uint64_t ticket,uint64_t workload,int *complete); // present owner; partial upper bound or NAN
void vk_init(void);   // once, from mtl_init or the first use

// ---- memory pools (gfx_vk_core.c): the guest's pool memory is GPU memory (AHardwareBuffer mapped over it) ----
typedef struct { uint64_t lo, hi; VkBuffer buf; VkDeviceMemory mem; void *ahb; int zero_copy, noncoherent; uint8_t *shadow, *baseline, **baseline_parts; uint64_t serial, base, end; int flags, synced, baseline_complete, baseline_disabled; uint64_t stamp, stamp0; const void *span; uint64_t boff; void *slab; uint32_t slot; int used, lazy; uint32_t lazy_n; uint64_t lazy_at, left; int has_inner; uint64_t allocation_bytes; } vkpool_t;   // used: vk_pool_of has found it (DM_VK_MEMLOG); lazy: 1, no buffer until the GPU first uses it (pool_back), 2, that failed for good; lazy_n, lazy_at: failed tries, no try before (pool_ns); left: a length from lo that covers the pages a failed try left on a buffer it dropped (copied back when the pool is removed, unless a later try covered them); has_inner: sticky flag when a smaller guest pool overlaps this pool; disable unlocked cache hits so nested pools win; boff: [lo, hi) is at this offset of buf (a slab slot; 0 otherwise); serial: unique per pool made (caches of views over a pool's buffer key on it); [base, end): the game's pool, of which [lo, hi) is one chunk (ZC_CHUNK); flags: the NVN pool's (vk_pool_set_flags); baseline: last synchronized GPU-copy contents; baseline_complete: refreshed by a full completion merge, consumed by the next sync; synced, stamp, stamp0, span: a copied pool's incremental sync
vkpool_t *vk_pool_of(uint64_t addr, uint64_t len);   // the pool containing [addr, addr+len), NULL if none
int vk_buf_at(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off);   // GPU buffer + offset of a pool address range
// Pools that could not be made zero-copy keep a GPU copy refreshed before each submission (vk_pools_sync, called from mtl_sub_begin)
int vk_pools_sync(VkCommandBuffer cb);

// ---- submissions (gfx_vk_core.c) ----
void vk_guest_flow_feedback(uint64_t source_ticket,uint64_t lifecycle_epoch,uint32_t cadence_us,int stressed);
void vk_guest_flow_external_cost(uint64_t source_ticket,uint64_t lifecycle_epoch,double ms);
void vk_guest_flow_display_cost(uint64_t source_ticket,uint64_t lifecycle_epoch,double ms);
unsigned vk_guest_reconstruction_flags(void);
void vk_guest_flow_source_trim(uint64_t source_ticket);
void vk_guest_flow_surface_reset(void);
typedef struct vksub vksub_t;
VkCommandBuffer vk_cmd(void);          // the current submission's main command buffer (recording)
int vk_readback_ranges(void);
void vk_readback_unknown(void);   // force full cached-pool merge for this submission
int vk_sub_open(void);                 // a submission is being recorded
VkCommandBuffer vk_upload_cmd(void);   // the current submission's upload command buffer (runs before the main one)
void *vk_scratch_try(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off); // NULL on recoverable allocation failure; no span published
void *vk_scratch(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off);   // host-visible memory that lives until this submission completes
void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m);   // destroyed once the GPU has passed the current submission
void vk_defer_free_image(VkImage i, VkDeviceMemory m);
VkDeviceMemory vk_image_memory(const VkMemoryRequirements *req, uint32_t type, VkDeviceSize *off, void **sub);   // NULL on failure; *sub: a slot of a shared block, or NULL (memory of its own)
void vk_defer_free_image_sub(VkImage i, void *sub);
void vk_defer_free_view(VkImageView v);
void vk_defer_free_bview(VkBufferView v);   // a texel buffer view, destroyed when this submission completes
void vk_defer_free_pipeline(VkPipeline p); // after the reserved submission fence completes
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l);    // from this submission's descriptor pools
uint64_t vk_fence_done(void);   // full host/resource retirement, including guest publication
uint64_t vk_gpu_execution_done(void); // ordered GPU completion only; not safe for recycling

// ---- formats and textures (gfx_vk_tex.c) ----
// dec: a BC format the device lacks, decoded on the CPU (gfx_vk_tex.c bc_decode) into vk, dbpp bytes a texel; bw, bh and bpb stay the guest's blocks
typedef struct { VkFormat vk; VkComponentMapping swz; uint8_t kind; uint8_t depth, stencil, compressed, is_int, is_sint, bw, bh, bpb, dec, dbpp; } vkfmt_t;
const vkfmt_t *vk_fmt(int nvn_format);   // NULL when the format has no Vulkan counterpart on this device
static inline int vk_view_selects_stencil(const vkfmt_t *format, const tex_t *texture, const view_t *view) {
    if (!format->stencil) return 0;
    if (!format->depth) return 1;
    return view && view->set_dsmode ? view->dsmode == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL : texture->stencil;
}
void vk_bc_decode(const vkfmt_t *f, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint32_t z, uint8_t *dst);   // (f->dec) gfx_vk_tex.c bc_decode
typedef struct vkimg vkimg_t;
void vk_minimal_store(const vkimg_t *im,const tex_t *t,unsigned lv);
void vk_gpu_wrote(uint64_t a,uint64_t n);
struct vkimg {
    VkImageUsageFlags usage; VkImageCreateFlags cflags;   // as created (an imageless framebuffer names them)
    VkImage img; VkDeviceMemory mem; void *sub; VkFormat fmt; VkImageViewType vtype; VkImageAspectFlags aspect;
    uint32_t w, h, d, layers, levels, samples; int target, nvn_format;
    VkImageLayout layout;           // version 1 keeps every image in GENERAL after its first use
    uint8_t family_formats, family_closed;   // logical family members already shared; packaged metadata prevents adding new formats
    int packaged;                   // filled from guest memory (deswizzled upload), re-uploaded when its pages change
    uint64_t pkg_stamp; const void *pkg_span; uint64_t pkg_seen;
    uint64_t pkg_complete_seq, pkg_complete_serial; // prior exact, fully staged CPU upload
    uint64_t pkg_retry_frame, pkg_retry_seq; int pkg_upload_pending; // transient staging failure; do not treat dirty metadata as complete
    uint64_t pkg_hash;              // hash of the guest bytes it was last uploaded from: pages written around it with its own bytes unchanged keep what the GPU wrote (gfx_vk_tex.c vk_tex)
    const uint8_t *pkg_mem; size_t pkg_len; uint64_t pkg_used; int pkg_released;   // its storage, the present it was last drawn at, protection given up (vk_tex_sweep)
    uint64_t pkg_vgen; int pkg_sparse;   // a texture of a sparse virtual pool (read through its page table, nvn_sparse_copy): the mapping generation at its upload
    uint64_t bc_requirement_bytes;  // decoded binding requirement while in texture cache
    uint64_t used;                  // the present it was last looked up at (vk_tex: evict_overlaps)
    int looked;                     // looked up inside a submission once (vk_tex: its first use, when its content is decided; a lookup outside one records nothing)
    uint64_t rt_last, rt_frames;     // as an attachment: 1 + the present it was last drawn in, and in how many presents in a row up to it (gfx_vk_exec.c async_pipe)
    uint64_t fdz_frame;             // depth images: 1 + the present at which a fragment shader that replaces depth last wrote it (gfx_vk_exec.c fdz)
    int gpu_w;                      // the GPU wrote it: an attachment, a storage image, a copy or clear destination (gfx_vk_exec.c); lin_copy keeps that until the CPU writes its storage
    uint64_t lin_stamp; const void *lin_span; const uint8_t *lin_mem; size_t lin_len;   // lin_copy: the storage watched since the GPU wrote it
    uint64_t lin_gen;               // linear textures: the upload command buffer (g_up_gen) that last copied it from its pool (vk_tex: lin_copy)
    uint64_t depth_sub;   // the submission (gfx_vk_exec.c g_set_epoch) whose passes last used it as their depth attachment
    uint64_t depth_cut;   // and the command buffer within it (gfx_vk_exec.c g_cuts)
    int fixed_fmt;   // created with a format list (DM_VK_UBWC): views only in its format or its sRGB twin
    VkFormat fmt2;   // with fixed_fmt: the other format of its list (its sRGB twin), VK_FORMAT_UNDEFINED when the list is its format alone
    VkFormat fmt_cls[2];   // with fixed_fmt, an image flag and an uncompressed colour format: the uint and the sint format of its texel size, in its list (storage views: vk_tex_view_as)
    VkImageView full;              // a view of the whole image as created
    VkBufferView tbuf;              // buffer textures: a texel buffer view of the pool
    uint64_t last_use;              // submission fence of the last use
    vkimg_t *bc4_mask;              // private, CPU-proven R8 alpha sample backing; never a render/copy target
    VkImageView bc4_mask_view;
    uint64_t bc4_mask_seq, bc4_mask_bytes;
    int bc4_mask_disabled;
    vkimg_t *bc_draw;               // a block-compressed image drawn into through an uncompressed view: the image in that format, its size in blocks, that the passes
                                    // draw into in its place (gfx_vk_tex.c vk_tex_view_as), copied into it at each pass's end (gfx_vk_exec.c bc_draw_back)
    vkimg_t *bc_of;                 // such a stand-in: the block-compressed image it is drawn for
    uint32_t bc_lv, bc_ly, bc_nly;  // and the level and the layers (depth slices) of its last attachment view
    int bc_tried;                   // a block-compressed image: a stand-in was tried for it (one attempt: one log line, no image made at every pass)
    uint64_t pool; int64_t off, size; int flags;   // its storage (pool, offset, layout size) and NVN texture flags: images over the same memory find each other
    struct vkimg *ovl[8]; int novl;   // the other images over some of the same memory (a texture of another description over it: on the Switch it sees these texels)
    struct vk_rs_variant *rs_backing; // only populated by explicit backing exchange; logical dimensions/key stay unchanged
    struct vk_rs_variant *present_backing; // lazily adopted native allocation, not a resolution variant
    uint64_t rs_guest_addr; // captured direct guest address; zero means not proven
    uint8_t rs_presented; // asynchronous presentation may retain this owner
    uint64_t guest_clear_frame, guest_clear_write, guest_clear_submit, guest_clear_content; // last complete stored color clear
    uint64_t wseq, rseen;             // legacy potential writer and overlap report sequence
    uint64_t content_seq;            // recorded content generation, independent of attachment binding
    unsigned content_kind;           // VK_CONTENT_*; zero means not tracked
    nvn_texlayout plain_alias_layout; // eligible native GPU-only storage geometry; bpb=0 if unsupported
    uint64_t plain_alias_copy_seq, plain_alias_write; // complete stored producer's legacy binding sequence
    uint8_t plain_alias_incomplete, plain_alias_pending, plain_alias_zeroed;
};
// Physical resolution variants are deliberately separate from guest storage keys.
typedef struct vk_rs_variant {
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
    void *suballocation; // adopted native image: return slot rather than free shared memory
    VkDeviceSize bytes, native_bytes;
    uint8_t restore_budget, native_only;
    _Atomic unsigned refs; // cache/replay retirement and pending presentation
    VkImageLayout layout;
    VkFormat format;
    VkImageAspectFlags aspect;
    uint32_t logical_w, logical_h, physical_w, physical_h;
    uint64_t generation;
} vk_rs_variant;
void vk_present_offer_physical(const vkimg_t *src, const vkimg_t *display);

// Replay thread, outside any render pass. Variants are private scratch until
// raster/shader/alias virtualization is implemented; never substitute vk_tex().
vk_rs_variant *vk_rs_variant_create(const vkimg_t *logical, uint32_t w, uint32_t h);
// Isolated compute diagnostic only; never publishes a guest owner.
vk_rs_variant *vk_rs_storage_variant_create_private(uint32_t lw,uint32_t lh,uint32_t w,uint32_t h);
vk_rs_variant *vk_rs_scene_view(const vkimg_t *logical,uint32_t w,uint32_t h,VkFormat view);
vk_rs_variant *vk_rs_scene_variant(const vkimg_t *logical, uint32_t w, uint32_t h);
void vk_rs_variant_clear(VkCommandBuffer cb, vk_rs_variant *v);
enum { VK_RS_GROUP_SIZE = 9 };
typedef struct { vk_rs_variant *slot[VK_RS_GROUP_SIZE]; } vk_rs_images;
// Private group transaction, outside render passes on replay thread. Returns
// 0 on rejection, 1 on unchanged group, 2 on successful migration.
int vk_rs_group_migrate(vk_rs_images *group, const vkimg_t *const logical[VK_RS_GROUP_SIZE], uint32_t w, uint32_t h);
void vk_rs_group_retire(vk_rs_images *group);
// Requires exclusive ownership of the group, closed render pass and all
// future consumers using physical extents. Currently called ONLY by probe
// on detached owners. Native-only consumers are not yet routed.
int vk_rs_cache_exchange(vkimg_t *const owners[VK_RS_GROUP_SIZE], uint32_t w, uint32_t h);
// Real cache entry: native restoration only until future consumer/lifetime proof.
int vk_rs_cache_exchange_live(vkimg_t *const owners[VK_RS_GROUP_SIZE], uint32_t w, uint32_t h);
// Publish all owners of a certified lifetime transaction. Each owner must
// receive a complete clear before its first access.
int vk_rs_allocate_fresh_group(const tex_t *const *targets,unsigned count,uint32_t w,uint32_t h);
int vk_rs_suspend_discarded_group(void); // only after complete certified discard
void vk_rs_release_dormant(void); // retire discarded variants at target change
int vk_rs_scope_freeze_begin(void);
void vk_rs_scope_freeze_seal(void);
void vk_rs_scope_freeze_end(void);
// Immediately followed by the same complete clear on the replay thread.
vkimg_t *vk_rs_native_for_full_clear(const p_clear_tex *c);
int vk_rs_discard_target(const tex_t *t); // exact full target (view equivalence checked by caller), outside a pass
int vk_rs_pass_idle(void);
int vk_rs_require_native(vkimg_t *im); // explicit native-only boundary, outside a pass
uint64_t vk_rs_backing_bytes(void);
int vk_rs_cache_has_scaled(void);
// Experimental request coordinator: target does not imply effective scale.
int vk_rs_set_scale_request(unsigned percent);
void vk_rs_publish_source_frame(uint64_t present);
// Read-only preflight: 0 native, 1 compatible scaled owner, 2 restore.
int vk_rs_preflight_view(const tex_t *t,const view_t *v,int supported,nx_rs_draw_extent *extent);
int vk_rs_preflight_sampled_view(const tex_t *t,const view_t *v,int supported,nx_rs_draw_extent *extent);
int vk_rs_preflight_buffer(uint64_t addr,uint64_t size); // 1 only when disjoint from active owners
int vk_rs_cache_restore_all(void); // replay thread, closed pass; diagnostic fail-stop on allocation failure
// Replay/cache owner only. Returns a separate retained native generation,
// or NULL on invalid handoff/allocation failure; never dereference after drop.
vk_rs_variant *vk_present_backing_acquire(vkimg_t *im);
void vk_rs_variant_retire(vk_rs_variant *v);
void vk_rs_variant_destroy(vk_rs_variant *v); // only after fence or before any recording
// Opt-in lifetime graph. No graph storage is allocated on the native path.
enum { VK_RS_TRACK_GRAPH=1, VK_RS_TRACK_PROVENANCE=2 };
extern int g_vk_rs_tracking;
static inline int vk_rs_tracking(void) { return (__atomic_load_n(&g_vk_rs_tracking, __ATOMIC_RELAXED)&VK_RS_TRACK_GRAPH)!=0; }
static inline int vk_rs_provenance(void) { return __atomic_load_n(&g_vk_rs_tracking, __ATOMIC_RELAXED)!=0; }
void vk_rs_note(vkimg_t *im, uint32_t flags);
void vk_rs_note_group(vkimg_t *const *images, unsigned count);
vkimg_t *vk_tex_for_present(const tex_t *t);
vkimg_t *vk_rs_copy_source(const tex_t *t); // certified whole-display transfer only
void vk_bc_cache_requirements(uint64_t live[7], uint64_t peak[7]);
vkimg_t *vk_tex(const tex_t *t);                                 // the image of a texture object (created, uploaded or refreshed as needed)
void vk_lrz_forget(vkimg_t *im);                                 // an image is being dropped: the pass code forgets it (gfx_vk_exec.c)
int vk_window_bottom_up(void);                                   // the game draws in lower-left origin mode: its window image is stored bottom-up (gfx_vk_exec.c)
int vk_tex_trace_alias(vkimg_t *im, uint64_t shader, unsigned stage, unsigned binding,
                       uint64_t submission, int pass, uint64_t capture, vkimg_t *producer);
enum { VK_CONTENT_GPU = 1, VK_CONTENT_CPU = 2 };
void vk_tex_note_content_write(vkimg_t *im, unsigned kind);
void vk_tex_mark_written(vkimg_t *im);
int vk_tex_bc_alias_pending(void);
// A failed required alias copy rejects this consumer; later bindings retry.
int vk_tex_bc_alias_flush(VkCommandBuffer cb);
int vk_tex_plain_alias_enabled(void);
void vk_tex_plain_alias_sample(vkimg_t *im);
void vk_tex_bc_alias_sample(vkimg_t *im);
int vk_tex_bc_alias_request_pair(vkimg_t *src,vkimg_t *dst);
// False only when a proven required alias copy could not be recorded.
int vk_tex_plain_alias_sync(VkCommandBuffer cb, vkimg_t *im);
void vk_tex_plain_alias_bind_attachment(vkimg_t *im);
void vk_tex_plain_alias_request(vkimg_t *im);
int vk_tex_plain_alias_compute_base(vkimg_t *im);
void vk_tex_plain_alias_storage_hazard(vkimg_t *im);
void vk_tex_bc_alias_publish(VkCommandBuffer cb, vkimg_t *src);
VkBufferView vk_tbuf_snapshot(const tex_t *t, int *direct);
VkImageView vk_tex_view(const tex_t *t, const view_t *v, int dim, int arrayed, int as_attachment, vkimg_t **img_out);   // a view for sampling / storage / rendering
VkImageView vk_img_exact_color_view(vkimg_t *im,VkFormat fmt,int attach);
VkImageView vk_img_exact_color_view_range(vkimg_t *im,VkFormat fmt,int attach,uint32_t mip,uint32_t base,uint32_t count);
VkImageView vk_img_exact_depth_view_range(vkimg_t *im,uint32_t mip,uint32_t base,uint32_t count);
VkImageView vk_tex_view_as(const tex_t *t, const view_t *v, int dim, int arrayed, int as_attachment, vkimg_t **img_out, VkFormat want);   // the same, in the format want (a storage view of the shader's integer class; 0: the texture's own)
VkImageView vk_tex_storage_view(const tex_t *t, const view_t *v, int dim, int arrayed, vkimg_t **img_out, VkFormat want);
VkFormat vk_storage_int_fmt(uint32_t bytes,unsigned spv); // exact declared integer storage view when supported
VkFormat vk_int_fmt(uint32_t bytes, int sint);   // the uint (or sint) format of a texel size (1, 2, 4, 8, 16 bytes) that can be stored into; VK_FORMAT_UNDEFINED when none (gfx_vk_tex.c)
void vk_watch(const vkimg_t *im, const char *what);   // DM_VK_WATCH (gfx_vk_exec.c)
vkimg_t *vk_tex_by_id(int tid, const view_t **view_out, const tex_t **tex_out);   // registered texture ID → image (NULL if none)
VkSampler vk_samp_by_id(int sid);
extern __thread VkFormat vk_view_fmt; extern __thread uint32_t vk_view_layers;   // the format and layer count of the view vk_tex_view last returned on this thread
extern __thread VkImageSubresourceRange vk_view_range;
VkImageView vk_dummy_view(int dim, int arrayed, int ms, int storage, int numeric); // 0 float, 1 uint, 2 sint
VkImageView vk_dummy_storage_view(int dim,int arrayed,int ms,unsigned spv);
VkSampler vk_dummy_sampler(void);
VkSampler vk_dummy_sampler_nearest(void);
VkBufferView vk_dummy_tbuf(int storage);
VkBufferView vk_dummy_tbuf_typed(int storage,int numeric); // 0 float, 1 uint, 2 sint
VkBufferView vk_dummy_storage_tbuf(unsigned fmt);
void vk_end_pass_land(void);   // vk_end_pass, then the deferred uniform updates land (before copies, dispatches, the submission's end)
void vk_img_barrier_all(VkCommandBuffer cb);   // version 1: one global memory barrier (all images stay in GENERAL)
void vk_tex_prepare(VkCommandBuffer cb, vkimg_t *im);   // first use: transition from UNDEFINED to GENERAL (and upload a packaged texture)

// ---- shaders (gfx_vk_shader.c) ----
enum { RK_SUPPORT, RK_CBUF, RK_C1, RK_DRV, RK_SBUF, RK_UBO_PTR, RK_SBUF_UBO, RK_TEX, RK_TBUF, RK_IMG, RK_IMG_TBUF, RK_TEX_C2A, RK_TEX_UBO, RK_TBUF_UBO, RK_IMG_UBO, RK_TEXD, RK_SAMPD, RK_UNKNOWN = 255 };
enum { RD_UBO, RD_SSBO, RD_SAMPLED, RD_STORAGE, RD_TBUF, RD_STORAGE_TBUF, RD_IMAGE, RD_SAMPLER };
enum { RS_NONE, RS_TEX, RS_SLOT, RS_ID, RS_UBO };
typedef struct __attribute__((packed)) { uint8_t kind, desc, dim, flags; uint16_t binding, count; int16_t reg; uint8_t samp, fmt; int32_t off, samp_arg; } dmsv_bind;
_Static_assert(sizeof(dmsv_bind) == 20, "dmsv_bind");
#include "gfx_vk_descriptor_traits.h"
typedef struct {
    uint64_t key; int stage;          // NVN stage: 0 vertex 1 fragment 2 geometry 3 tess control 4 tess eval 5 compute
    VkShaderModule mod;
    VkDescriptorSetLayout dsl; int set;   // the set this stage's bindings were moved to (vertex 0, fragment 1, geometry 2, compute 0)
    int nbind; const dmsv_bind *b;
    const uint8_t *c1; uint32_t c1_len, refl_extra_len; VkBuffer c1_buf; VkDeviceSize c1_off;
    uint32_t local[3];
    uint16_t cbuf_extent[96]; // proven read prefix in bytes, zero means entire binding
    uint8_t tbuf_numeric[96];          // runtime-only scalar class recovered from original SPIR-V (0 unknown)
    uint8_t dyn[96]; int ndyn;          // bindings of uniform buffers bound with a dynamic offset (gfx_vk_exec.c stage_set), and their count
    int xfb; uint32_t xfb_stride[4];    // a vertex shader that captures transform feedback (its SPIR-V has the Xfb execution mode), and each buffer's stride
    uint32_t world_r16; // bit per binding rewritten to decode the sampled RG8 byte pair, 0 if native
    VkShaderModule guest_bilinear;
    int guest_filter_certified, guest_bilinear_attempted;
    uint32_t *spv, nspv;                // its SPIR-V as the module was made from it, for the variants below
    struct { uint64_t um, im, r32; uint32_t xo; int fd; VkShaderModule mod; } var[8]; int nvar;
    struct vk_shader_variant_extra *extra_variants;   // variants whose sampled bindings (bit = index in b) of an integer view read uint (um) / int (im) texels,
                                                                                    // that declare the vec4 outputs xo (bit = location) the next stage reads, and (fd) that write gl_FragDepth = gl_FragCoord.z
    int depth_repl;                     // a fragment shader that writes gl_FragDepth (DepthReplacing / DepthGreater / DepthLess)
    uint32_t in_locs, out_locs;         // the vec4 (or per-vertex vec4) inputs and outputs it declares, by location
    uint64_t float_outputs_cache;       // atomic immutable SPIR-V output mask plus valid bit
    unsigned desc_traits;               // replay-owned immutable reflection classification
    int setmemo;                        // gfx_vk_exec.c stage_set: 1 its set may be memoized per stage, 2 not (it reads handles or addresses from uniform buffer memory), 0 not known yet
    int wmem;                           // gfx_vk_exec.c shader_wmem: 1 it writes memory (stores to storage buffers or images, atomics), 2 not, 0 not known yet
} vkshader_t;
int vk_shader_stage(uint64_t key);
vkshader_t *vk_shader(uint64_t key, int stage);   // NULL when the bundle has no such shader
vkshader_t *vk_shader_gs_topo(vkshader_t *gs, VkPrimitiveTopology topo);   // the geometry shader translated for the draw's input primitive (shader_vk.py gs_variant_key); gs when there is none
VkShaderModule vk_shader_module(vkshader_t *s, uint64_t um, uint64_t im, uint64_t r32, uint32_t xo, int fd);   // the module, or its variant (integer views; extra outputs; fragment depth written)
VkShaderModule vk_shader_guest_bilinear(vkshader_t *s);
void vk_shaders_open(const char *path);
VkBuffer vk_support_buffer(void);
// Optional trailer is absent in old bundles. Lookup is used only by scaled path.
int vk_shader_resolution_binding(const vkshader_t *s, unsigned binding, unsigned *slot, unsigned *flags);
typedef nx_rs_draw_sample_entry vk_rs_sample_scale;
// Only for the scaled replay path. Identity returns the original immutable
// support buffer. Nonidentity data is submission-owned, not mutable globally.
int vk_shader_resolution_support(const vkshader_t *s, float target_scale,
                                 const vk_rs_sample_scale *samples, unsigned count,
                                 VkDescriptorBufferInfo *out);
VkBuffer vk_zero_buffer(void);
VkBuffer vk_default_attribute_buffer(void);

// ---- replay (gfx_vk_exec.c) ----
uint64_t vk_descriptor_capacity_skips(void);
uint64_t vk_view_dim_mismatches(void);
uint64_t vk_pool_baseline_failures(void);
int vk_present_fence_failure(void);
int vk_replay_failure(void);
void vk_pool_sync_stats(uint64_t *synced, uint64_t *baseline);
void vk_dq_wait_stats(uint64_t *full, uint64_t *ns, uint64_t *drains);
void vk_exec_reset(void);
void vk_exec_resume(void);   // new internal segment, retaining conditional state
extern int g_vk_cpu_ready;   // live diagnostic switch; default on
int vk_cpu_has_pending_writes(void);
void vk_cpu_ready(uint64_t addr, uint64_t size);
void vk_cpu_ready_words(uint64_t addr, uint32_t count);
int vk_gpu_pending(uint64_t addr, uint64_t size);
int vk_bridge_storage(uint64_t addr,uint64_t len,int sparse,uint64_t epoch,VkDescriptorBufferInfo *out);
int vk_tile_cpu_readable(uint64_t addr, uint64_t size);
int vk_rc_operand(uint64_t addr, uint64_t *value);
int vk_ubd_has_pending(void);
int vk_ubd_overlaps(uint64_t addr, uint64_t size);
void vk_sub_resume(void);   // per submission
void vk_end_pass(void);     // close an open render pass

// ---- presentation (gfx_vk_present.c) ----
void vk_present_init(void);
uint64_t vk_present(const tex_t *t, double period, const int crop[4]);
enum { PT_DISPATCH = 0xd15 };   // vk_pass_ts: a dispatch timed as a pass (its format field)


// Mark driver cache updates, including same-sized payload changes.
void vk_pipeline_cache_changed(void);
void vk_pipeline_prewarm_source(uint64_t ticket,uint64_t epoch,int stressed);
