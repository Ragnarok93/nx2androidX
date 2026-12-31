// Android port, Vulkan backend: presentation (see gfx_vk.h).
// With a window (the app's ANativeWindow, dm_front_window): the game's swap chain texture is scaled into a Vulkan swapchain image (aspect kept, black borders) and
// presented with FIFO (vsync) pacing. Headless (dmhost from adb shell): frames are counted, and DM_VK_SHOT=n1,n2,... writes those presented frames as PPM files to
// DM_VK_SHOT_DIR (default DM_ROOT), which is how a run without a screen is checked.
#include "gfx_vk.h"
#include "gfx_vk_resolution_live.h"
#include "gfx_vk_fence_wait.h"
#include "gfx_vk_adpf_threads.h"
#include "crash_trace.h"
#include <android/native_window.h>
#include <jni.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <errno.h>
#include "overlay_layout.h"
#include "pixel_font.h"
#include "overlay_vert.spv.h"
#include "overlay_frag.spv.h"
void crash_thread_init(void);   // the signal alternate stack is per thread (dm.h): the present thread faults on a bad frame, and without it the crash is silent
#include "rot_vert.spv.h"
#include "rot_frag.spv.h"
#include "fsr_vert.spv.h"
#include "fsr_easu_frag.spv.h"
#include "fsr_rcas_frag.spv.h"
#include "gsr1_frag.spv.h"
#include "vivid_frag.spv.h"
#include "spatial_upscaler.h"
#include "gfx_vk_output_target.h"
#include "gfx_vk_capture_scale.h"
#include "gfx_vk_source_continuity.h"
#include "gfx_vk_menu_recon.h"
#include "gfx_vk_fg_flow.h"
#include "gfx_vk_fg_coordination.h"
#include "gfx_vk_present_admission.h"
#include "gfx_vk_present_source.h"
#include "gfx_vk_present_slot.h"
#include "gfx_vk_surface_format.h"
#include "gfx_vk_source_budget.h"
#include "gfx_vk_recon_headroom.h"
#include "gfx_vk_present_gpu_cost.h"
#include "gfx_vk_present_cpu_timing.h"
#include "gfx_vk_display_feedback.h"
#include "gfx_vk_display_mode.h"
#include "gfx_vk_replay_spans.h"
#include "gfx_vk_replay_work.h"
#include "gfx_vk_pace_policy.h"
#include "gfx_vk_native_fifo.h"
#include "dm_framegen.h"
static dm_recon_menu_status g_menu_recon;
static dm_fg_menu_status g_menu_fg;
static dm_recon_continuity g_recon_source;
static dm_source_budget g_source_budget;
static dm_recon_headroom g_recon_headroom;
double vk_source_budget_ms(uint64_t ticket,uint64_t workload,int *complete) {
    return dm_source_budget_observed(&g_source_budget,ticket,workload,vk_replay_source_ms(ticket),complete);
}
extern uint64_t dm_front_lifecycle_epoch(void);

__attribute__((weak)) ANativeWindow *dm_front_window(void) { return NULL; }
__attribute__((weak)) int dm_external_active(void) { return 0; }
static uint64_t g_presents;
// Vulkan present IDs include overlay redraws; only the game's tickets have a time for the NVN frame statistics.
enum { PRES_TIMES = 64 };
static struct { uint64_t ticket, ns; } g_pres_t[PRES_TIMES];
static dm_display_feedback g_pres_ids;
static uint64_t g_display_epoch;
static dm_display_mode g_display;  // Only accessed under g_present_mu.
__attribute__((weak)) dm_display_info dm_front_display_info(void) {
    return (dm_display_info){.arr=-1, .display_id=-1};
}
__attribute__((weak)) int dm_menu_display_pacing(void) { return DM_PACING_AUTO; }
static pthread_mutex_t g_pres_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_pres_recorded;   // display times recorded so far (present_time_record): none after 240 presents with display timing on, the hand-over time stands in
static void present_time_begin(uint64_t ticket, uint64_t ns) {   // ns: the time to report now (no display times on this device), or 0 for the display's
    pthread_mutex_lock(&g_pres_mu);
    g_pres_t[ticket % PRES_TIMES] = (typeof(g_pres_t[0])){ticket, ns};
    pthread_mutex_unlock(&g_pres_mu);
}
static void present_time_map(uint32_t id,uint64_t ticket,uint64_t source,uint64_t submitted_ns,uint64_t accepted_ns,uint64_t desired_ns) {
    dm_display_map(&g_pres_ids,id,ticket,source,submitted_ns,accepted_ns,desired_ns);
}
static const dm_display_output *present_time_record(uint32_t id,uint64_t ns) {
    const dm_display_output *m=dm_display_record(&g_pres_ids,id,ns);
    if(!m||!m->ticket)return m; // generated and redraw never update guest timing
    pthread_mutex_lock(&g_pres_mu);
    typeof(g_pres_t[0]) *p=&g_pres_t[m->ticket%PRES_TIMES];
    // A swapchain rebuild may have cleared a queued ticket's registration.
    // The current mapping proves real delivery; restore only an empty slot.
    if(!p->ticket||p->ticket==m->ticket){p->ticket=m->ticket;p->ns=ns;g_pres_recorded++;}
    pthread_mutex_unlock(&g_pres_mu);
    return m;
}
static void present_time_reset(void) {   // the old swapchain's pending results cannot describe the new one
    g_display = (dm_display_mode){0};
    ++g_display_epoch;
    g_pres_recorded = 0;
    dm_display_clear(&g_pres_ids);
    pthread_mutex_lock(&g_pres_mu); memset(g_pres_t, 0, sizeof g_pres_t); pthread_mutex_unlock(&g_pres_mu);
}
static double present_time_get(uint64_t ticket) {
    pthread_mutex_lock(&g_pres_mu);
    typeof(g_pres_t[0]) *p = &g_pres_t[ticket % PRES_TIMES];
    double t = ticket && p->ticket == ticket ? p->ns / 1e9 : 0;
    pthread_mutex_unlock(&g_pres_mu);
    return t;
}
static VkSurfaceKHR g_surf; static VkSwapchainKHR g_swap; static VkImage g_simg[8]; static uint32_t g_nsimg; static VkExtent2D g_sext; static VkFormat g_sfmt;
// The swapchain's format follows the window texture's sRGB-ness: a blit from an sRGB image into a UNORM one decodes to linear and stores that unencoded, which darkened the whole
// picture (Donkey Kong Country Returns HD presents RGBA8_SRGB, NVN format 0x38; issue #4). The Switch scans the window texture's bytes out as they are, and an SRGB -> SRGB blit
// decodes and encodes them again. UNORM games keep the UNORM swapchain. The overlay drawn after the blit is encoded too in an sRGB swapchain, so it shows a little lighter there
static VkFormat g_want = VK_FORMAT_R8G8B8A8_UNORM;
static int g_present_failed;
static _Atomic int g_present_fence_failure;
int vk_present_fence_failure(void) {
    return atomic_load_explicit(&g_present_fence_failure, memory_order_relaxed);
}

static void present_fence_failure(const char *source, VkResult result) {
    g_present_failed = 1;
    atomic_store_explicit(&g_present_fence_failure, result, memory_order_relaxed);
    VKLOG("[RED] %s failed (%d); retaining in-flight resources", source, result);
}
// Acquire semaphores belong to submission slots. Present wait semaphores
// belong to swapchain images: reacquisition proves the old present wait
// has completed, while the graphics submission fence alone does not.
#include "gfx_vk_native_present.h"
static vk_native_present_consumers g_native_consumers;
static void present_native_collect(void) {
    for (unsigned i=0;i<VK_NATIVE_PRESENT_CONSUMERS;i++) {
        VkFence fence=g_native_consumers.slots[i].fence;
        if (fence && vkWaitForFences(V.dev,1,&fence,VK_TRUE,0)==VK_SUCCESS)
            vk_native_present_retire(&g_native_consumers,fence);
    }
}
static VkSemaphore g_acq[8], g_done_sem[8]; static VkFence g_pfence[8]; static VkCommandPool g_ppool; static VkCommandBuffer g_pcb[8]; static uint32_t g_pi;
// The present owner records exact fence completion until the same slot is
// reset. Timing collection usually learns this before the slot cycles back.
static unsigned g_present_fence_ready;
// Publish teardown before waiting for the presenter. Only unacquired
// transactions can yield. Successful acquisitions must still be consumed.
static unsigned g_window_losses;
static unsigned g_fg_wsi_relief;
static dm_present_acquire_history g_acquire_history;
static int window_retiring(void) {
    return __atomic_load_n(&g_window_losses, __ATOMIC_ACQUIRE) != 0;
}
// The CPU atlas staging buffer is read only by its most recent upload.
// Presentation is serialized under g_present_mu. Clear before fence reuse.
static uint64_t mono_ns(void);
// g_present_mu remains held. A pending teardown may stop waiting, but
// only VK_SUCCESS permits reuse. Keep the original total wait budget.
static VkResult present_wait_slot(VkFence fence,uint64_t budget) {
    if (!budget) return vkWaitForFences(V.dev,1,&fence,VK_TRUE,0);
    const uint64_t slice=20000000ull;
    uint64_t start=mono_ns(),left=budget;
    while (left && !window_retiring()) {
        uint64_t ns=left<slice?left:slice;
        VkResult result=vkWaitForFences(V.dev,1,&fence,VK_TRUE,ns);
        if (result!=VK_TIMEOUT) return result;
        uint64_t elapsed=mono_ns()-start;
        if (elapsed>=budget) break;
        left-=ns;
        if (left>budget-elapsed) left=budget-elapsed;
    }
    return VK_TIMEOUT;
}
static int g_overlay_upload_slot=-1;
// The last submitted atlas use (copy or draw) covers all earlier uses on
// the same presentation queue. Descriptor replacement requires this proof,
// not merely retirement of the staging buffer's last reader.
static int g_overlay_use_slot=-1;
static void overlay_upload_retire(unsigned slot) {
    if(g_overlay_upload_slot==(int)slot)g_overlay_upload_slot=-1;
    if(g_overlay_use_slot==(int)slot) {
        g_overlay_use_slot=-1;g_overlay_upload_slot=-1;
    }
}
static int overlay_upload_ready(int redraw) {
    if(g_overlay_upload_slot<0)return 1;
    unsigned slot=(unsigned)g_overlay_upload_slot;
    // Only paused redraws may wait for menu responsiveness. Gameplay and
    // generated outputs must not stall for an optional panel update.
    unsigned bit=1u<<slot;
    if (!(g_present_fence_ready & bit) &&
        present_wait_slot(g_pfence[slot],redraw?1000000000ull:0)!=VK_SUCCESS)
        return 0;
    g_present_fence_ready |= bit;
    overlay_upload_retire(slot);return 1;
}
static int overlay_atlas_ready(int redraw) {
    if(g_overlay_use_slot<0)return 1;
    unsigned slot=(unsigned)g_overlay_use_slot;
    unsigned bit=1u<<slot;
    if (!(g_present_fence_ready & bit) &&
        present_wait_slot(g_pfence[slot],redraw?1000000000ull:0)!=VK_SUCCESS)
        return 0;
    g_present_fence_ready |= bit;
    overlay_upload_retire(slot);return 1;
}
#ifdef __ANDROID__
static struct { uint64_t ticket; uint32_t id; } g_trace_outputs[8];

static void crash_trace_present(enum dm_crash_trace_event event, uint64_t ns,
                                uint64_t source, uint64_t id, uint64_t detail) {
    if (source && dm_crash_trace_available())
        dm_crash_trace_record(event, ns, source, id, detail);
}
#endif
static VkQueryPool g_pres_cost_queries;
static dm_present_gpu_cost g_pres_cost;
static vk_pace_cost_history g_compose_cost;
static vk_pace_cost_key g_compose_slot_key[DM_PRESENT_GPU_SLOTS];
static uint32_t g_compose_slot_id[DM_PRESENT_GPU_SLOTS], g_pace_id;
static ANativeWindow *g_win;
static VkImageView g_sview[8];
// Where the game's picture lies in the window (fractions: x, y, width, height; aspect kept, black borders around it), for the front end's touch points, which hle_touch.c
// takes relative to the picture: normalized by the whole window, a tap in Unpacking's 3040x1904 window (97 px borders) was off by up to 5% of the height
static _Atomic uint32_t g_pic[4] = {0, 0, 1u << 20, 1u << 20};
static void vk_pic_set(float x, float y, float w, float h) { atomic_store(&g_pic[0], (uint32_t)(x * (1 << 20))); atomic_store(&g_pic[1], (uint32_t)(y * (1 << 20))); atomic_store(&g_pic[2], (uint32_t)(w * (1 << 20))); atomic_store(&g_pic[3], (uint32_t)(h * (1 << 20))); }
void dm_picture_rect(float r[4]) { for (int i = 0; i < 4; i++) r[i] = (float)atomic_load(&g_pic[i]) / (1 << 20); }
__attribute__((weak)) int dm_overlay_visible(void) { return 0; }
__attribute__((weak)) int dm_overlay_menu_visible(void) { return 1; }
__attribute__((weak)) float dm_overlay_scale(void) { return 1; }
__attribute__((weak)) void dm_overlay_knob(int stick, float *dx, float *dy) { (void)stick; *dx = *dy = 0; }
__attribute__((weak)) int64_t dm_overlay_pressed(int ctl, uint64_t bit) { (void)ctl; (void)bit; return 0; }
__attribute__((weak)) int dm_menu_state(void) { return -1; }
__attribute__((weak)) int dm_menu_scroll_units(void) { return 0; }
__attribute__((weak)) int dm_menu_audio_available(void) { return 0; }
__attribute__((weak)) int dm_overlay_fps(void) { return 0; }   // front_android.c: the pause menu's Show FPS
__attribute__((weak)) int dm_save_note(char *out, int cap) { if (cap > 0) out[0] = 0; return OVX_IDLE; }   // front_player.c: the save manager's rows
__attribute__((weak)) int dm_save_rows(ov_srow rows[OVM_ROWS]) { (void)rows; return 0; }
__attribute__((weak)) int dm_overlay_custom(int layout, int ctl, float *x, float *y, float *s) { (void)layout; (void)ctl; (void)x; (void)y; *s = 1; return 0; }
__attribute__((weak)) int dm_overlay_custom_ver(void) { return 0; }
__attribute__((weak)) int dm_overlay_hidden(int layout, int ctl) { (void)layout; (void)ctl; return 0; }
__attribute__((weak)) int dm_overlay_off(int layout, int ctl) { (void)layout; (void)ctl; return 0; }
__attribute__((weak)) float dm_overlay_opacity(void) { return 0.6f; }
__attribute__((weak)) int dm_overlay_layout(void) { return 0; }
__attribute__((weak)) int dm_text_entry(char *title, int tcap, char *text, int xcap, int *sel, int *shift) { (void)title; (void)tcap; (void)text; (void)xcap; (void)sel; (void)shift; return 0; }
static void pace_reset(void); static void ov_fb_drop(void);
// Pre-rotation. A landscape window on a panel whose own orientation is portrait (the Retroid Pocket 5: 1080x1920, the window 1920x1080, currentTransform
// ROTATE_90) left the turn to Android's compositor, and its display hardware does not rotate such a layer: SurfaceFlinger composited it on the GPU every
// frame ("CLIENT", "ROT_90" in its layer table) and showed a new frame only every second vsync, 30 fps on screen whatever the game made. With the surface's
// rotation as the swapchain's preTransform the images are in the panel's orientation and the display shows them as they are: the frame is composed as before
// (blit and overlay) into an image in the window's orientation (g_rot.img), and one draw (shaders/rot.*) copies it turned into the swapchain image.
// DM_VK_PRETRANSFORM=0 (at the next swapchain) leaves the turn to the compositor; it needs dynamic rendering, else the compositor turns it as before
static VkSurfaceTransformFlagBitsKHR g_pre = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;   // the swapchain's preTransform
static VkExtent2D g_next;   // the swapchain images' extent: the window's (g_sext), or the panel's orientation when pre-rotated
static struct { VkImage img; VkDeviceMemory mem; VkImageView view; VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkDescriptorPool pool; VkDescriptorSet set;
                VkSampler samp; VkPipeline pipe; VkFormat pfmt; } g_rot;
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to);
#include "gfx_vk_reconstruction.h"
#include "gfx_vk_spatial.h"
static void rot_drop_image(void) {
    if (g_rot.view) vkDestroyImageView(V.dev, g_rot.view, NULL);
    if (g_rot.img) vkDestroyImage(V.dev, g_rot.img, NULL);
    if (g_rot.mem) vkFreeMemory(V.dev, g_rot.mem, NULL);
    g_rot.view = VK_NULL_HANDLE; g_rot.img = VK_NULL_HANDLE; g_rot.mem = VK_NULL_HANDLE;
}
static int present_wait_idle(void) {
    extern pthread_mutex_t g_vk_queue_mu;
    pthread_mutex_lock(&g_vk_queue_mu);
    VkResult idle=vkDeviceWaitIdle(V.dev);
    pthread_mutex_unlock(&g_vk_queue_mu);
    if (idle!=VK_SUCCESS) {
        g_present_failed=1;
        VKLOG("[RED] presentation device idle failed (%d); retaining resources",idle);
        return 0;
    }
    // On a healthy present owner every allocated fence is either born
    // signaled or belongs to a successful queue submission. Device idle
    // proves their completion; never infer this after a fatal reset/submit.
    if (!g_present_failed) for (unsigned i=0;i<sizeof g_pfence/sizeof g_pfence[0];++i)
        if (g_pfence[i]) g_present_fence_ready|=1u<<i;
    g_overlay_upload_slot=-1;g_overlay_use_slot=-1;
    return 1;
}
// Source-level GPU presentation estimate, including generated outputs. The
// existing fence owns each query pair; no query or fence is waited here.
static void present_cost_publish(uint64_t ticket) {
    double ms=dm_present_gpu_ms(&g_pres_cost,ticket);
    if(!isfinite(ms))return;
    if(dm_source_budget_display(&g_source_budget,ticket,ms)){
        const dm_source_budget_row *r=&g_source_budget.rows[ticket%DM_SOURCE_BUDGET_SLOTS];
        if(r->guest_valid)vk_guest_flow_display_cost(ticket,r->guest_epoch,ms);
    }
    dm_recon_headroom_display(&g_recon_headroom,ticket,ms);
}
static void present_cost_retire(unsigned slot) {
    if(!g_pres_cost_queries||!g_pres_cost.slot_ticket[slot])return;
    uint64_t stamp[2],ns=0;
    const vk_replay_span span={0,1};
    int valid=vkGetQueryPoolResults(V.dev,g_pres_cost_queries,2*slot,2,sizeof stamp,
        stamp,sizeof stamp[0],VK_QUERY_RESULT_64_BIT)==VK_SUCCESS&&
        vk_replay_spans_ns(stamp,2,&span,1,V.timestamp_bits,V.props.limits.timestampPeriod,&ns);
    if (valid) vk_pace_cost_record(&g_compose_cost, g_compose_slot_key[slot], g_compose_slot_id[slot], ns);
    present_cost_publish(dm_present_gpu_retire(&g_pres_cost,slot,ns,valid));
}
static void present_cost_collect(void) {
    if(g_pres_cost_queries) for(unsigned slot=0;slot<DM_PRESENT_GPU_SLOTS;slot++)
        if(g_pres_cost.slot_ticket[slot]&&((g_present_fence_ready & (1u<<slot)) ||
            vkWaitForFences(V.dev,1,&g_pfence[slot],VK_TRUE,0)==VK_SUCCESS)) {
            g_present_fence_ready |= 1u << slot;
            vk_native_present_retire(&g_native_consumers,g_pfence[slot]);
            present_cost_retire(slot);
        }
    // Native leases are independent of timestamp availability. Poll only
    // untimed presentation consumers; FG owns its separate fence ring.
    for(unsigned i=0;i<VK_NATIVE_PRESENT_CONSUMERS;i++) {
        VkFence fence=g_native_consumers.slots[i].fence;
        if(!fence)continue;
        for(unsigned slot=0;slot<sizeof g_pfence/sizeof g_pfence[0];slot++) {
            if(g_pfence[slot]!=fence)continue;
            if(g_pres_cost_queries && slot<DM_PRESENT_GPU_SLOTS && g_pres_cost.slot_ticket[slot])break;
            unsigned bit=1u<<slot;
            if((g_present_fence_ready&bit)||vkWaitForFences(V.dev,1,&fence,VK_TRUE,0)==VK_SUCCESS) {
                g_present_fence_ready|=bit;
                vk_native_present_retire(&g_native_consumers,fence);
            }
            break;
        }
    }
}
static uint64_t present_fg_compose_cost(int cw,int ch,VkExtent2D picture) {
    const uint32_t geometry[]={cw,ch,picture.width,picture.height,g_sext.width,g_sext.height};
    return vk_pace_fg_compose_ns(&g_compose_cost,geometry,(uint32_t)g_sfmt,(uint32_t)g_pre,g_pace_id+1);
}
static void present_cost_begin(uint64_t ticket) {
    if(g_pres_cost_queries)dm_present_gpu_begin(&g_pres_cost,ticket);
}
static void present_cost_close(uint64_t ticket) {
    dm_present_gpu_close(&g_pres_cost,ticket);
    present_cost_publish(ticket);
}
static void present_cost_reset(void) {
    g_acquire_history=(dm_present_acquire_history){0};
    dm_present_gpu_clear(&g_pres_cost);
    memset(&g_compose_cost, 0, sizeof g_compose_cost);
#ifdef __ANDROID__
    memset(g_trace_outputs, 0, sizeof g_trace_outputs);
#endif
}
void dm_perf_source_gpu_publish(uint64_t ticket,uint64_t epoch,int64_t ns);
// The present owner retries only recent complete rows: replay completion may
// arrive after the presentation query. Neither owner waits for GPU timing.
static void adpf_publish_recent(uint64_t current) {
    for(unsigned age=0;age<8&&age<current;++age){
        uint64_t t=current-age,epoch=0;
        dm_source_budget_row *r=&g_source_budget.rows[t%DM_SOURCE_BUDGET_SLOTS];
        if(r->ticket!=t||r->gpu_published||!r->fg_tracked||!r->fg_known||!r->recon_known||!r->display_known)continue;
        double ms=dm_source_budget_full_gpu(&g_source_budget,t,vk_replay_source_ms(t),&epoch);
        if(!isfinite(ms)||ms<0.||ms>=(double)INT64_MAX/1e6)continue;
        dm_perf_source_gpu_publish(t,epoch,(int64_t)(ms*1e6));
        r->gpu_published=1;
    }
}
static void swap_destroy(void) {
    if (g_swap && !present_wait_idle()) return;
    vk_quality_recovery_fg_cancel();
    vk_quality_recovery_temporal_cancel();
    pace_reset();
    g_flow.ticket = 0;
    dm_flow_budget_invalidate(&g_flow.policy);
    dm_recon_source_invalidate(&g_recon_source);
    vk_guest_flow_surface_reset();
    g_spatial.ticket = 0; // a redraw must not reuse pre-rebuild output geometry
    g_spatial.coordination_deferred_ticket = 0;
    present_time_reset();
    present_cost_reset(); // old swapchain batches cannot describe new geometry
    if (g_swap) {
        present_native_collect(); ov_fb_drop();
        for (uint32_t i = 0; i < g_nsimg; i++) {
            if (g_sview[i]) vkDestroyImageView(V.dev, g_sview[i], NULL);
            if (g_done_sem[i]) vkDestroySemaphore(V.dev, g_done_sem[i], NULL);
            g_sview[i] = VK_NULL_HANDLE; g_done_sem[i] = VK_NULL_HANDLE;
        }
        vkDestroySwapchainKHR(V.dev, g_swap, NULL); g_swap = VK_NULL_HANDLE;
    }
    g_nsimg = 0;
    rot_drop_image();
    g_pre = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    if (g_surf) { vkDestroySurfaceKHR(V.inst, g_surf, NULL); g_surf = VK_NULL_HANDLE; }
}
// The objects of the rotated copy: the pipeline (once per swapchain format) and the image the frame is composed into (the window's size); 0 = not available
static int rot_setup(void) {
    if (!g_rot.dsl) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}; VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps};
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VkResult r = vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_rot.dsl);
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_rot.dsl, 1, &pr};
        if (!r) r = vkCreatePipelineLayout(V.dev, &pl, NULL, &g_rot.layout);
        if (!r) r = vkCreateDescriptorPool(V.dev, &pi, NULL, &g_rot.pool);
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_rot.pool, 1, &g_rot.dsl};
        if (!r) r = vkAllocateDescriptorSets(V.dev, &ai, &g_rot.set);
        if (!r) r = vkCreateSampler(V.dev, &si, NULL, &g_rot.samp);
        if (r) { VKRED_ONCE(110, "pre-rotation: descriptor set, layout or sampler: %d; the compositor turns the picture", r); return 0; }
    }
    if (g_rot.pfmt != g_sfmt) {
        if (g_rot.pipe) { vkDestroyPipeline(V.dev, g_rot.pipe, NULL); g_rot.pipe = VK_NULL_HANDLE; }
        VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
        VkShaderModuleCreateInfo vc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof rot_vert_spv, rot_vert_spv};
        VkShaderModuleCreateInfo fc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof rot_frag_spv, rot_frag_spv};
        VkResult r = vkCreateShaderModule(V.dev, &vc, NULL, &vm); if (!r) r = vkCreateShaderModule(V.dev, &fc, NULL, &fm);
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL},
                                                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {0, 0, 0, 0, 0, 0, 0, 0xf};
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &g_sfmt};
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci, 0, 2, ss, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &cbs, &dy, g_rot.layout, VK_NULL_HANDLE};
        if (!r) r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &g_rot.pipe);
        vk_pipeline_cache_changed();
        if (vm) vkDestroyShaderModule(V.dev, vm, NULL); if (fm) vkDestroyShaderModule(V.dev, fm, NULL);
        if (r) { g_rot.pipe = VK_NULL_HANDLE; VKRED_ONCE(111, "pre-rotation: pipeline for format %d: %d; the compositor turns the picture", g_sfmt, r); return 0; }
        g_rot.pfmt = g_sfmt;
    }
    rot_drop_image();
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, g_sfmt, {g_sext.width, g_sext.height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VkResult r = vkCreateImage(V.dev, &ic, NULL, &g_rot.img);
    VkMemoryRequirements rq = {0}; if (!r) vkGetImageMemoryRequirements(V.dev, g_rot.img, &rq);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r) r = vkAllocateMemory(V.dev, &ai, NULL, &g_rot.mem);
    if (!r) r = vkBindImageMemory(V.dev, g_rot.img, g_rot.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_rot.img, VK_IMAGE_VIEW_TYPE_2D, g_sfmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vkCreateImageView(V.dev, &vi, NULL, &g_rot.view);
    if (r) { rot_drop_image(); VKRED_ONCE(112, "pre-rotation: the %ux%u image: %d; the compositor turns the picture", g_sext.width, g_sext.height, r); return 0; }
    VkDescriptorImageInfo ii = {g_rot.samp, g_rot.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_rot.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    return 1;
}
static int swap_make(void) {
    if (g_present_failed) return 0;
    ANativeWindow *w = dm_front_window();
    if (w != g_win) { swap_destroy(); if (g_present_failed) return 0; g_win = w; }
    if (!w) return 0;
    int ww = ANativeWindow_getWidth(w), wh = ANativeWindow_getHeight(w);
    if (g_swap && ww > 0 && wh > 0 && ((uint32_t)ww != g_sext.width || (uint32_t)wh != g_sext.height)) swap_destroy();
    if (g_present_failed) return 0;
    if (g_swap) return 1;
    VkAndroidSurfaceCreateInfoKHR si = {VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, NULL, 0, w};
    VkSurfaceKHR surface;
    VkResult r = vkCreateAndroidSurfaceKHR(V.inst, &si, NULL, &surface);
    if (r != VK_SUCCESS) {
        if (r==VK_ERROR_DEVICE_LOST) present_fence_failure("Android surface creation",r);
        return 0;
    }
    g_surf = surface;
    VkSurfaceCapabilitiesKHR caps;
    r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.pd, g_surf, &caps);
    if (r != VK_SUCCESS) goto surface_unavailable;
    VkSurfaceFormatKHR sf[32];
    uint32_t nf = sizeof sf / sizeof sf[0];
    r = vkGetPhysicalDeviceSurfaceFormatsKHR(V.pd, g_surf, &nf, sf);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) goto surface_unavailable;
    if (nf > sizeof sf / sizeof sf[0] || !dm_present_sdr_format(sf,nf,g_want,&g_sfmt)) {
        r=VK_ERROR_FORMAT_NOT_SUPPORTED;
        goto surface_unavailable;
    }
    if (g_sfmt != g_want) VKRED_ONCE(95, "the surface offers no format %d for the window texture: its picture is %s", g_want, g_want == VK_FORMAT_R8G8B8A8_SRGB ? "darker" : "lighter");
    g_sext = ww > 0 && wh > 0 ? (VkExtent2D){(uint32_t)ww, (uint32_t)wh} : caps.currentExtent;
    if (!g_sext.width || !g_sext.height || g_sext.width == UINT32_MAX || g_sext.height == UINT32_MAX)
        goto surface_unavailable;
    uint32_t n = caps.minImageCount < 3 ? 3 : caps.minImageCount; if (caps.maxImageCount && n > caps.maxImageCount) n = caps.maxImageCount;
    int want = 1; { const char *e = getenv("DM_VK_PRETRANSFORM"); if (e && *e) want = atoi(e) != 0; }
    VkSurfaceTransformFlagBitsKHR turn = (VkSurfaceTransformFlagBitsKHR)(caps.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR));
    g_pre = want && turn && (caps.supportedTransforms & turn) && V.has_dynrender && rot_setup() ? turn : VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    g_next = g_pre == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ? g_sext : (VkExtent2D){g_sext.height, g_sext.width};
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, g_surf, n, g_sfmt, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, g_next, 1,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, g_pre,
        (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_PRESENT_MODE_FIFO_KHR, 1, VK_NULL_HANDLE};
    VkSwapchainKHR swap;
    r = vkCreateSwapchainKHR(V.dev, &ci, NULL, &swap);
    if (r) { VKLOG("[RED] swapchain creation failed: %d", r); goto surface_unavailable; }
    g_swap = swap;
    uint32_t images = sizeof g_simg / sizeof g_simg[0];
    r = vkGetSwapchainImagesKHR(V.dev, g_swap, &images, g_simg);
    if (r != VK_SUCCESS || !images) goto surface_unavailable;
    g_nsimg = images;
    for (uint32_t i = 0; i < g_nsimg; i++) { VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_simg[i], VK_IMAGE_VIEW_TYPE_2D, g_sfmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkImageView view;
        r = vkCreateImageView(V.dev, &vi, NULL, &view);
        if (r != VK_SUCCESS) goto surface_unavailable;
        g_sview[i] = view;
        VkSemaphoreCreateInfo sem = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore done = VK_NULL_HANDLE;
        r = vkCreateSemaphore(V.dev, &sem, NULL, &done);
        if (r != VK_SUCCESS) goto surface_unavailable;
        g_done_sem[i] = done;
    }
    if (!g_ppool) {
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf}; VKCHK(vkCreateCommandPool(V.dev, &pci, NULL, &g_ppool));
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_ppool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 8}; VKCHK(vkAllocateCommandBuffers(V.dev, &ai, g_pcb));
        if(V.timestamp_bits&&V.props.limits.timestampComputeAndGraphics){
            VkQueryPoolCreateInfo qi={VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,NULL,0,VK_QUERY_TYPE_TIMESTAMP,2*DM_PRESENT_GPU_SLOTS};
            if(vkCreateQueryPool(V.dev,&qi,NULL,&g_pres_cost_queries)!=VK_SUCCESS)g_pres_cost_queries=VK_NULL_HANDLE;
        }
        for (int i = 0; i < 8; i++) {
            VkSemaphoreCreateInfo s = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VKCHK(vkCreateSemaphore(V.dev, &s, NULL, &g_acq[i]));
            VkFenceCreateInfo f = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT}; VKCHK(vkCreateFence(V.dev, &f, NULL, &g_pfence[i]));
        }
    }
    if (g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) VKLOG("swapchain %ux%u format %d, %u images, pre-rotated (transform %#x; the window %ux%u)", g_next.width, g_next.height, g_sfmt, g_nsimg, (unsigned)g_pre, g_sext.width, g_sext.height);
    else VKLOG("swapchain %ux%u format %d, %u images%s", g_sext.width, g_sext.height, g_sfmt, g_nsimg, turn ? " (the compositor turns the picture)" : "");
    return 1;
surface_unavailable:
    VKRED_ONCE(96, "presentation surface unavailable: %d", r);
    if (r==VK_ERROR_DEVICE_LOST) present_fence_failure("presentation surface setup",r);
    else swap_destroy();
    return 0;
}
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, from, to,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
// ---- the on-screen gamepad: rasterized on the CPU once per window size (half resolution), blended over each frame ----
// The texture is the static layer (w x h), a strip of sprites under it (sh rows) and the pause menu's panel under that (pw x ph). The sprites: each stick's
// knob, drawn every frame where the finger holds it; the menu button, drawn on its own at OV_MENU_ALPHA whether the gamepad is shown or not; a white disc, the
// glow over a pressed round button (a wider one glows in its own shape); a black block, the dimming behind the menu. sp: each sprite in the strip (centre x, y,
// half width and height, texels; 0 = none). The panel is rasterized again whenever the menu's state (dm_menu_state) changes. The rows under the panel
// (gh) are the standalone FPS glyphs. Rasterize them before uploading the overlay texture.
// With a theme in the APK (overlay_theme.c), the gamepad is its sprites instead: an atlas per layout in a texture of its own (g_tt), uploaded once, every
// control drawn from it on each present; the procedural layer is then only the menu's panel and the dimming.
enum { SP_DISC = OV_N, SP_BLACK, SP_WHITE, SP_ACCENT, SP_N };   // (black, white, accent: solid blocks, the dimming and the layout editor's frames)
#define OV_FPS_CHARS "0123456789 FPS-CBATORELGNVHZX.MD"
#define OV_FPS_HOT "0123456789-SOCBAT"   // Only temperature glyphs need a red copy.
#define OV_FPS_ATLAS OV_FPS_CHARS OV_FPS_HOT
static struct { VkImage img; VkDeviceMemory mem; VkImageView view; VkSampler samp; VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkDescriptorPool pool; VkDescriptorSet set;
                VkPipeline pipe; VkFormat pfmt; uint32_t w, h, sh, pw, ph, gh, gs; VkBuffer up; VkDeviceMemory upm; uint8_t *px; int uploaded, panel, panel_scroll, lay, cver; float sp[SP_N][4];
                VkRenderPass rp; VkFramebuffer fb[8]; VkImageView fbview[8]; VkExtent2D fbext[8]; } g_ov;
static struct { const ov_theme *t; VkImage img; VkDeviceMemory mem; VkImageView view; VkDescriptorSet set; VkBuffer up; VkDeviceMemory upm; uint32_t upk; int ready; } g_tt[2];   // per layout
// Without dynamic rendering (a Vulkan 1.1 / 1.2 device, V.has_dynrender) the overlay draws in a render pass object over the swapchain image: one pass for the swapchain's
// format (load and store, the image already in COLOR_ATTACHMENT_OPTIMAL), and a framebuffer per swapchain image, made again when its view or the extent changes
static VkRenderPass ov_rp(void) {
    static VkFormat fmt; if (g_ov.rp && fmt == g_sfmt) return g_ov.rp;
    if (g_ov.rp) { vkDestroyRenderPass(V.dev, g_ov.rp, NULL); g_ov.rp = VK_NULL_HANDLE; }   // the swapchain's format changed (g_want); swap_destroy dropped its framebuffers
    fmt = g_sfmt;
    VkAttachmentDescription a = {0, g_sfmt, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                 VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference r = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &r, NULL, NULL, 0, NULL};
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &a, 1, &sp, 0, NULL};
    if (vkCreateRenderPass(V.dev, &ci, NULL, &g_ov.rp)) { VKRED_ONCE(93, "overlay render pass failed"); g_ov.rp = VK_NULL_HANDLE; }
    return g_ov.rp;
}
// every overlay framebuffer goes with the views or the pass it was made for: a view handle made again later may have the same value (ov_fb would take it for its own)
static void ov_fb_drop(void) { for (int i = 0; i < 8; i++) { if (g_ov.fb[i]) vkDestroyFramebuffer(V.dev, g_ov.fb[i], NULL); g_ov.fb[i] = VK_NULL_HANDLE; g_ov.fbview[i] = VK_NULL_HANDLE; g_ov.fbext[i] = (VkExtent2D){0, 0}; } }
static VkFramebuffer ov_fb(uint32_t idx) {
    if (idx >= 8 || !ov_rp()) return VK_NULL_HANDLE;
    if (g_ov.fb[idx] && g_ov.fbview[idx] == g_sview[idx] && g_ov.fbext[idx].width == g_sext.width && g_ov.fbext[idx].height == g_sext.height) return g_ov.fb[idx];
    if (g_ov.fb[idx]) vkDestroyFramebuffer(V.dev, g_ov.fb[idx], NULL);   // (swap_destroy drops them all with the views; here only an extent change)
    VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, g_ov.rp, 1, &g_sview[idx], g_sext.width, g_sext.height, 1};
    if (vkCreateFramebuffer(V.dev, &ci, NULL, &g_ov.fb[idx])) { VKRED_ONCE(94, "overlay framebuffer failed"); g_ov.fb[idx] = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    g_ov.fbview[idx] = g_sview[idx]; g_ov.fbext[idx] = g_sext;
    return g_ov.fb[idx];
}
static int ov_round(const ov_ctl *c) { return c->w == c->h; }
static uint32_t ov_layout_sprites(uint32_t w, uint32_t h) {   // places the sprites, returns the strip's height
    float x = 4, top = (float)h, mr = 0, disc = 0, b[4];
    for (int i = 0; i < OV_N; i++) { ov_box(&OV_CTLS[i], (float)w, (float)h, b); if (OV_CTLS[i].kind == OV_BUTTON && ov_round(&OV_CTLS[i]) && b[2] > disc) disc = b[2]; }
    for (int i = 0; i < SP_N; i++) {
        const ov_ctl *c = i < OV_N ? &OV_CTLS[i] : NULL; float hw = 0, hh = 0;
        if (!c) hw = hh = i == SP_DISC ? disc : 6;
        else { ov_box(c, (float)w, (float)h, b);
            if (c->kind == OV_STICK_L || c->kind == OV_STICK_R) hw = hh = b[2] * OV_KNOB;
            else if (c->kind == OV_MENU || (c->kind == OV_BUTTON && !ov_round(c))) { hw = b[2]; hh = b[3]; } }   // a wider button's glow is its own shape
        g_ov.sp[i][2] = hw; g_ov.sp[i][3] = hh; if (!hw) continue; g_ov.sp[i][0] = x + hw + 2; x += 2 * hw + 8; if (hh > mr) mr = hh;
    }
    for (int i = 0; i < SP_N; i++) g_ov.sp[i][1] = top + mr + 4;
    return (uint32_t)(2 * mr + 8);
}
static void ov_plot(uint8_t *px, uint32_t w, uint32_t h, int x, int y, uint8_t a, uint8_t v) {
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
    uint8_t *p = px + 4 * ((size_t)y * w + (size_t)x); if (p[3] >= a) return;
    p[0] = p[1] = p[2] = v; p[3] = a;
}
static void ov_circle(uint8_t *px, uint32_t w, uint32_t h, float cx, float cy, float r, float ring) {
    for (int y = (int)(cy - r - 2); y <= (int)(cy + r + 2); y++) for (int x = (int)(cx - r - 2); x <= (int)(cx + r + 2); x++) {
        float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
        if (d <= r && d >= r - ring) ov_plot(px, w, h, x, y, 150, 255);   // the ring
        else if (d < r - ring) ov_plot(px, w, h, x, y, 50, 30);           // a dark, see-through inside
    }
}
static void ov_box_ring(uint8_t *px, uint32_t w, uint32_t h, const ov_ctl *c, const float b[4], float ring) {   // ov_circle for any control's shape (b: ov_box)
    for (int y = (int)(b[1] - b[3] - 2); y <= (int)(b[1] + b[3] + 2); y++) for (int x = (int)(b[0] - b[2] - 2); x <= (int)(b[0] + b[2] + 2); x++) {
        float d = ov_sdf(c, b, x - b[0], y - b[1]);
        if (d <= 0 && d >= -ring) ov_plot(px, w, h, x, y, 150, 255);
        else if (d < -ring) ov_plot(px, w, h, x, y, 50, 30);
    }
}
const uint8_t *dm_overlay_font(void);   // overlay_theme.c
typedef struct { uint8_t *px; uint32_t w, h; } ov_plain;
static void ov_text_plot(void *u, int x, int y) { const ov_plain *o = u; ov_plot(o->px, o->w, o->h, x, y, 220, 255); }
static void ov_text(uint8_t *px, uint32_t w, uint32_t h, float cx, float cy, const char *s, int scale) {
    const uint8_t *f = dm_overlay_font(); ov_plain o = {px, w, h};
    pf_draw(f, s, (int)(cx - pf_width(f, s) * scale / 2.0f), (int)(cy + PF_CAP * scale / 2.0f), scale, ov_text_plot, &o);
}
// colour drawing for the menu button and the panel: straight alpha, "over" blending, shapes antialiased by their distance
typedef struct { uint8_t *px; uint32_t stride, x0, y0, w, h; } ov_canvas;   // a w x h window of rows `stride` texels wide, at (x0, y0)
static void cv_blend(const ov_canvas *cv, int x, int y, const uint8_t c[4], float cov) {
    if (x < 0 || y < 0 || (uint32_t)x >= cv->w || (uint32_t)y >= cv->h || cov <= 0) return;
    uint8_t *p = cv->px + 4 * ((size_t)(cv->y0 + y) * cv->stride + cv->x0 + x);
    float a = c[3] / 255.0f * (cov > 1 ? 1 : cov), da = p[3] / 255.0f, oa = a + da * (1 - a);
    if (oa <= 0) return;
    for (int k = 0; k < 3; k++) p[k] = (uint8_t)((c[k] * a + p[k] * da * (1 - a)) / oa + 0.5f);
    p[3] = (uint8_t)(oa * 255 + 0.5f);
}
static void cv_rrect(const ov_canvas *cv, float x0, float y0, float x1, float y1, float rad, const uint8_t c[4]) {   // a filled rounded rectangle
    if (x1 <= x0 || y1 <= y0) return;
    rad = fmaxf(0, fminf(rad, fminf(x1-x0,y1-y0)/2));
    float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2 - rad, hy = (y1 - y0) / 2 - rad;
    for (int y = (int)y0 - 1; y <= (int)y1 + 1; y++) for (int x = (int)x0 - 1; x <= (int)x1 + 1; x++) {
        float qx = fabsf(x + 0.5f - cx) - hx, qy = fabsf(y + 0.5f - cy) - hy, ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
        float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - rad;
        cv_blend(cv, x, y, c, 0.5f - d);
    }
}
static void cv_disc(const ov_canvas *cv, float cx, float cy, float r, const uint8_t c[4]) { cv_rrect(cv, cx - r, cy - r, cx + r, cy + r, r, c); }
static void cv_box(const ov_canvas *cv, const ov_ctl *c, const float b[4], float inset, const uint8_t col[4]) {   // a control's shape filled (b: ov_box), inset texels in
    for (int y = (int)(b[1] - b[3]) - 1; y <= (int)(b[1] + b[3]) + 1; y++) for (int x = (int)(b[0] - b[2]) - 1; x <= (int)(b[0] + b[2]) + 1; x++)
        cv_blend(cv, x, y, col, 0.5f - (ov_sdf(c, b, x + 0.5f - b[0], y + 0.5f - b[1]) + inset));
}
static void cv_ring(const ov_canvas *cv, float cx, float cy, float r, float t, const uint8_t c[4]) {
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
        cv_blend(cv, x, y, c, fminf(0.5f - (d - r), 0.5f + (d - (r - t))));
    }
}
static float cv_text_w(const char *s, int scale) { return (float)(pf_width(dm_overlay_font(), s) * scale); }
typedef struct { const ov_canvas *cv; const uint8_t *c; } cv_ink;
static void cv_text_plot(void *u, int x, int y) { const cv_ink *k = u; cv_blend(k->cv, x, y, k->c, 1); }
static void cv_text(const ov_canvas *cv, float x, float cy, const char *s, int scale, const uint8_t c[4]) {   // x: the left edge
    cv_ink k = {cv, c}; pf_draw(dm_overlay_font(), s, (int)(x + 0.5f), (int)(cy + PF_CAP * scale / 2.0f + 0.5f), scale, cv_text_plot, &k);
}
// The standalone Java dialogs use the same dark Material 3 roles.
static const uint8_t M3_SURFACE[4] = {33, 33, 36, 255},
    M3_CONTAINER[4] = {41, 41, 46, 255}, M3_HIGH[4] = {52, 52, 57, 255},
    M3_PRIMARY[4] = {169, 202, 255, 255}, M3_ON_PRIMARY[4] = {5, 40, 88, 255},
    M3_SECONDARY[4] = {35, 53, 82, 255}, M3_ON_SECONDARY[4] = {169, 202, 255, 255},
    M3_ON_SURFACE[4] = {246, 246, 248, 255}, M3_VARIANT[4] = {188, 188, 197, 255},
    M3_OUTLINE[4] = {138, 138, 149, 255}, M3_DIVIDER[4] = {66, 66, 73, 255},
    M3_ERROR[4] = {242, 184, 181, 255};
enum { M3_CELL = 48, M3_GLYPHS = 95, M3_BASE = 35, M3_LEFT = 3 };
static uint8_t m3_alpha[M3_GLYPHS * M3_CELL * M3_CELL];
static jint m3_adv[M3_GLYPHS];
static _Atomic int m3_cap;
JNIEXPORT void JNICALL Java_org_nx2a_MenuTypography_installAtlas(JNIEnv *env, jclass cls, jbyteArray alpha, jintArray adv, jint cap) {
    (void)cls;
    if (atomic_load(&m3_cap) || !alpha || !adv || cap < 12 || cap > 32 ||
        (*env)->GetArrayLength(env, alpha) != (jsize)sizeof m3_alpha ||
        (*env)->GetArrayLength(env, adv) != M3_GLYPHS) return;
    (*env)->GetByteArrayRegion(env, alpha, 0, sizeof m3_alpha, (jbyte *)m3_alpha);
    (*env)->GetIntArrayRegion(env, adv, 0, M3_GLYPHS, m3_adv);
    if (!(*env)->ExceptionCheck(env)) atomic_store_explicit(&m3_cap, cap, memory_order_release);
}
static int m3_ascii(const char *s) {
    if (!s || !atomic_load_explicit(&m3_cap, memory_order_acquire)) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) if (*p < 32 || *p > 126) return 0;
    return 1;
}
static int m3_pixel_scale(float scale) { return (int)fmaxf(1, floorf(scale)); }
static float m3_text_w(const char *s, float scale) {
    if (!s) return 0;
    if (!m3_ascii(s)) return cv_text_w(s, m3_pixel_scale(scale));
    float advance = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) advance += m3_adv[*p - 32] / 64.0f;
    return advance * PF_CAP * scale / atomic_load(&m3_cap);
}
static void m3_text(const ov_canvas *cv, float x, float cy, const char *s, float scale, const uint8_t color[4]) {
    if (!s) return;
    if (!m3_ascii(s)) { cv_text(cv, x, cy, s, m3_pixel_scale(scale), color); return; }
    float factor = (float)(PF_CAP * scale) / atomic_load(&m3_cap);
    float top = cy + PF_CAP * scale / 2.0f - M3_BASE * factor;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        const uint8_t *glyph = m3_alpha + (*p - 32) * M3_CELL * M3_CELL;
        float left = x - M3_LEFT * factor;
        for (int py = (int)floorf(top); py < (int)ceilf(top + M3_CELL * factor); py++)
            for (int px = (int)floorf(left); px < (int)ceilf(left + M3_CELL * factor); px++) {
                float sx = (px + 0.5f - left) / factor - 0.5f, sy = (py + 0.5f - top) / factor - 0.5f;
                int ix = (int)floorf(sx), iy = (int)floorf(sy);
                if (ix < 0 || iy < 0 || ix >= M3_CELL - 1 || iy >= M3_CELL - 1) continue;
                float fx = sx - ix, fy = sy - iy;
                const uint8_t *a = glyph + iy * M3_CELL + ix;
                float cov = ((a[0] * (1-fx) + a[1] * fx) * (1-fy) +
                    (a[M3_CELL] * (1-fx) + a[M3_CELL+1] * fx) * fy) / 255.0f;
                cv_blend(cv, px, py, color, cov);
            }
        x += m3_adv[*p - 32] / 64.0f * factor;
    }
}
// Fractional atlas scaling avoids large integer jumps between typography roles.
static float m3_fit_scale(const char *s,float preferred,float room) {
    float width=m3_text_w(s,preferred);
    if(width<=room || width<=0) return preferred;
    float scale=preferred*fmaxf(0.01f,room/width);
    return m3_ascii(s)?scale:(float)m3_pixel_scale(scale);
}
static void m3_bounded_text(const ov_canvas *cv,float x,float cy,const char *label,float scale,float room,int right,const uint8_t color[4]) {
    if(room<=0)return;
    char shown[256];snprintf(shown,sizeof shown,"%s",label);
    // Keep the role readable and shorten unusually long runtime strings.
    float fitted=m3_fit_scale(shown,scale,room);
    if(fitted<scale*0.78f)fitted=scale*0.78f;
    if(m3_text_w(shown,fitted)>room){
        while(shown[0]&&(strlen(shown)>sizeof shown-4||m3_text_w(shown,fitted)+m3_text_w("...",fitted)>room))pf_chop(shown,strlen(shown));
        if(m3_text_w("...",fitted)>room)return;
        strcat(shown,"...");
    }
    float width=m3_text_w(shown,fitted);
    m3_text(cv,right?x-width:x,cy,shown,fitted,color);
}
static const uint8_t C_WHITE[4] = {255, 255, 255, 255}, C_ACCENT[4] = {255, 60, 142, 255}, C_HOT[4] = {255, 64, 48, 255};
static void ov_menu_icon(const ov_canvas *cv, const ov_ctl *c, const float b[4]) {   // the menu button: a dark pill with a ring and three bars
    static const uint8_t fill[4] = {20, 20, 26, 170}, ring[4] = {255, 255, 255, 210};
    float r = b[3], t = fmaxf(2, r * 0.07f);
    for (int y = (int)(b[1] - b[3]) - 1; y <= (int)(b[1] + b[3]) + 1; y++) for (int x = (int)(b[0] - b[2]) - 1; x <= (int)(b[0] + b[2]) + 1; x++) {
        float d = ov_sdf(c, b, x + 0.5f - b[0], y + 0.5f - b[1]);
        cv_blend(cv, x, y, fill, 0.5f - d); cv_blend(cv, x, y, ring, fminf(0.5f - d, 0.5f + d + t));
    }
    float bw = r * 0.50f, bt = fmaxf(2, r * 0.11f), gap = r * 0.30f, cx = b[0], cy = b[1];
    for (int k = -1; k <= 1; k++) cv_rrect(cv, cx - bw, cy + k * gap - bt / 2, cx + bw, cy + k * gap + bt / 2, bt / 2, C_WHITE);
}
// the text entry (front_player.c front_text_input), in the pause menu's panel: the game's title for it, the field with the text and a caret, the keyboard
// (overlay_layout.h ov_kb_*: the same rectangles the touches are tested against) with the highlighted key, and the controller's keys
static void ov_text_panel(const ov_canvas *cv) {
    char title[128], text[256]; int sel, shift; if (!dm_text_entry(title, sizeof title, text, sizeof text, &sel, &shift)) return;
    float W = (float)cv->w, H = (float)cv->h, p[4] = {0, 0, W, H}, pad = W * 0.03f;
    const uint8_t *bg = M3_CONTAINER, *field = M3_HIGH, *key = M3_SECONDARY, *dim = M3_VARIANT;
    cv_rrect(cv, 0, 0, W, H, H * 0.03f, bg);
    int ts = (int)fmaxf(1, roundf(H * 0.045f / PF_CAP)), xs = (int)fmaxf(1, roundf(H * 0.06f / PF_CAP)), ks = (int)fmaxf(1, roundf(H * 0.05f / PF_CAP)), hs = (int)fmaxf(1, roundf(H * 0.036f / PF_CAP));
    float room = W - 4 * pad;
    while (title[0] && m3_text_w(title, ts) > room) pf_chop(title, strlen(title));   // a long title is cut
    m3_text(cv, (W - m3_text_w(title, ts)) / 2, H * 0.07f, title, ts, M3_ON_SURFACE);
    cv_rrect(cv, pad, H * 0.14f, W - pad, H * 0.27f, H * 0.02f, field);
    char shown[260]; snprintf(shown, sizeof shown, "%s_", text);   // the caret
    const char *s = shown; while (*s && m3_text_w(s, xs) > room) pf_next(&s);   // the end of a long text
    m3_text(cv, 2 * pad, H * 0.205f, s, xs, M3_ON_SURFACE);
    static const char *wide[4] = {"Shift", "Space", "Del", "OK"};
    for (int i = 0; i < OVK_N; i++) {
        float r[4]; ov_kb_key(i, p, r);
        int on = i == sel || (i == OVK_SHIFT && shift);
        cv_rrect(cv, r[0], r[1], r[0] + r[2], r[1] + r[3], r[3] * 0.18f, i == sel ? M3_PRIMARY : on ? field : key);
        char one[2] = {(char)ov_kb_char(i, shift), 0}; const char *l = i < 40 ? one : wide[i - 40];
        int ls = ks; while (ls > 1 && m3_text_w(l, ls) > r[2] * 0.85f) ls--;   // a wide key's word fits inside it
        m3_text(cv, r[0] + (r[2] - m3_text_w(l, ls)) / 2, r[1] + r[3] / 2, l, ls, i == sel ? M3_ON_PRIMARY : i == OVK_OK ? M3_PRIMARY : M3_ON_SURFACE);
    }
    const char *k = "A key  B delete  Y shift  + OK  - cancel";   // one line, centred, smaller until it fits
    while (hs > 1 && m3_text_w(k, hs) > W - 2 * pad) hs--;
    m3_text(cv, (W - m3_text_w(k, hs)) / 2, H * 0.95f, k, hs, dim);
}
#define C_BG M3_CONTAINER
#define C_LINE M3_DIVIDER
#define C_HI M3_SECONDARY
#define C_DIM M3_VARIANT
#define C_OFF M3_HIGH
static void cv_button_scaled(const ov_canvas *cv, const float b[4], const char *l, int fill, int held, float preferred) {   // a rounded button with its word, as large as fits
    float rad = fminf(b[2], b[3]) * 0.5f, edge = fmaxf(1, b[3] * 0.055f);
    if (b[2] <= 2*edge || b[3] <= 2*edge) return;
    if (fill || held) cv_rrect(cv, b[0], b[1], b[0]+b[2], b[1]+b[3], rad, held ? M3_SECONDARY : M3_PRIMARY);
    else {
        cv_rrect(cv, b[0], b[1], b[0]+b[2], b[1]+b[3], rad, M3_OUTLINE);
        cv_rrect(cv, b[0]+edge, b[1]+edge, b[0]+b[2]-edge, b[1]+b[3]-edge, rad-edge, M3_CONTAINER);
    }
    float s = m3_fit_scale(l,preferred,b[2]*0.82f);
    m3_text(cv, b[0]+(b[2]-m3_text_w(l,s))/2, b[1]+b[3]/2, l, s, held ? M3_ON_SECONDARY : fill ? M3_ON_PRIMARY : M3_PRIMARY);
}
static void cv_button(const ov_canvas *cv,const float b[4],const char *l,int fill,int held) {
    cv_button_scaled(cv,b,l,fill,held,fmaxf(1,roundf(b[3]*0.40f/PF_CAP)));
}
// The pause menu (overlay_layout.h: the rows, the tabs, the slider's track), in the raster's panel rectangle. Its letters are as large as a row allows (0.30 of
// its height, about 2.7 mm on a 6.7" phone and 3.6 mm on the 8.8" tablet) and smaller only when the widest row would not fit beside its control
static const char *const OVM_LABELS[OVM_N] = {
    [OVM_OVERLAY]="Show gamepad", [OVM_OPACITY]="Opacity", [OVM_EDIT]="Edit layout",
    [OVM_RUMBLE]="Rumble", [OVM_FPS]="Show FPS", [OVM_MODE]="Mode",
    [OVM_EXPORT]="Export save", [OVM_IMPORT]="Import save", [OVM_PAD]="Face buttons",
    [OVM_AUDIO]="Audio output", [OVM_FG]="Lossless FG", [OVM_FG_MULT]="FG multiplier",
    [OVM_FG_FLOW]="FG flow scale", [OVM_FG_FIXED]="Fixed scale", [OVM_FG_PRESET]="Flow preset", [OVM_DRIVER]="Vulkan driver",
    [OVM_OUTPUT_HEIGHT]="Output Resolution", [OVM_OUTPUT_CUSTOM]="Custom resolution",
    [OVM_OUTPUT_AUTO]="Auto (display)", [OVM_OUTPUT_720]="720p", [OVM_OUTPUT_1080]="1080p",
    [OVM_OUTPUT_1440]="1440p", [OVM_OUTPUT_1800]="1800p", [OVM_OUTPUT_2160]="2160p (4K)",
    [OVM_OUTPUT_2880]="2880p (5K)", [OVM_OUTPUT_4320]="4320p (8K)", [OVM_OUTPUT_BACK]="Back",
    [OVM_VIVID]="HDR", [OVM_FSR]="Upscaler", [OVM_RCAS]="RCAS sharpening", [OVM_FSR_SHARP]="Sharpness", [OVM_RATE]="Frame rate", [OVM_DISPLAY_PACING]="Display pacing",
    [OVM_DRS]="Dynamic resolution", [OVM_DRS_MIN]="Minimum Scale",
    [OVM_DRS_NOW]="Actual scale", [OVM_DRS_HOOK]="Internal scaling", [OVM_RS_MAX]="Maximum Scale",
    [OVM_DIAG_OPEN]="Diagnostics", [OVM_DIAG_CAPTURE]="Start capture",
    [OVM_DIAG_EXPORT]="Export diagnostics", [OVM_DIAG_STATUS]="Capture status",
    [OVM_DIAG_STOP]="Stop capture",
    [OVM_DIAG_SNAPSHOT]="Debug level", [OVM_DIAG_DELAY]="Snapshot delay", [OVM_DIAG_FLAGS]="RADV test flags",
    [OVM_DIAG_BACK]="Back", [OVM_FLAG_DLC]="Shader cache coherency",
    [OVM_FLAG_DCC]="Color compression off", [OVM_FLAG_BC]="CPU BC decode",
    [OVM_FLAG_HIZ]="Depth compression off", [OVM_FLAGS_BACK]="Back",
    [OVM_FLAG_BC7_SRGB]="Exact BC7 sRGB",
    [OVM_FLAG_BC_SNORM]="Exact BC4/BC5 SNORM",
    [OVM_FLAG_BC5_ALIAS]="Disable BC5 aliasing",
    [OVM_FLAG_BC1_CPU]="CPU BC1 decode",
    [OVM_FLAG_BC2_CPU]="CPU BC2 decode",
    [OVM_FLAG_BC3_CPU]="CPU BC3 decode",
    [OVM_FLAG_BC4_CPU]="CPU BC4 decode",
    [OVM_FLAG_BC5_CPU]="CPU BC5 decode",
    [OVM_FLAG_BC6H_CPU]="CPU BC6H decode",
    [OVM_FLAG_BC7_CPU]="CPU BC7 decode",
    [OVM_FLAG_BC4_BC3]="BC4 via BC3",
    [OVM_BC_PAGE_OPEN]="Selective BC decode", [OVM_BC_PAGE_BACK]="Back",
    [OVM_RESUME]="Resume", [OVM_TAB]=""
};
static const char *const OVM_BUTTONS[OVM_N] = {
    [OVM_EDIT]="Edit", [OVM_EXPORT]="Export", [OVM_IMPORT]="Import", [OVM_AUDIO]="Select",
    [OVM_DIAG_OPEN]="Open", [OVM_DIAG_CAPTURE]="Start", [OVM_DIAG_EXPORT]="Save ZIP", [OVM_DIAG_STOP]="Stop",
    [OVM_DIAG_FLAGS]="Open",
    [OVM_DIAG_BACK]="Back", [OVM_FLAGS_BACK]="Back", [OVM_BC_PAGE_OPEN]="Open", [OVM_BC_PAGE_BACK]="Back"
};
static const char *const OVM_MODES[2] = {"Handheld", "Docked"};
static const char *const OVM_PADS[2] = {"Position", "Label"};
int dm_menu_fg_mult(void);
int dm_menu_fg_flow(void);
// The headless host link omits front_android.c. These weak fallbacks are
// overridden by the standalone game's live in-game Graphics controls.
__attribute__((weak)) int dm_menu_rate(void) { return 0; }
__attribute__((weak)) int dm_menu_rate_supported(void) { return 0; }
__attribute__((weak)) int dm_menu_drs_supported(void) { return 0; }
__attribute__((weak)) int dm_menu_drs_enabled(void) { return 0; }
__attribute__((weak)) int dm_menu_drs_actual(void) { return 100; }
__attribute__((weak)) int dm_menu_drs_min(void) { return 70; }
__attribute__((weak)) int dm_menu_rs_live(void) {return 0;}
__attribute__((weak)) int dm_menu_rs_mode(void) {return 0;}
__attribute__((weak)) int dm_menu_rs_max(void) {return 100;}
__attribute__((weak)) unsigned dm_gl_rs_percent(void) {return 0;}
__attribute__((weak)) unsigned dm_menu_rs_recorded(void) {return 0;}
__attribute__((weak)) int dm_vivid_enabled(void) { return 0; }
__attribute__((weak)) int dm_spatial_mode(void) { return SP_NATIVE; }
__attribute__((weak)) int dm_rcas_enabled(void) { return dm_spatial_mode() != SP_NATIVE; }
__attribute__((weak)) int dm_rcas_saved_strength(void) { return 50; }
__attribute__((weak)) int dm_fsr_sharpness(void) { return dm_rcas_enabled() ? dm_rcas_saved_strength() : 0; }
__attribute__((weak)) int dm_recon_output_height(void) { return 0; }
int dm_menu_fg_has_dll(void);
const char *dm_vk_driver_status(void);   // a controller's face buttons (front_android.c pad_labels)
__attribute__((weak)) void dm_menu_diag_option(int delay,char *out,int cap) { if(cap>0)snprintf(out,(size_t)cap,"%s",delay?"None":"Performance"); }
__attribute__((weak)) void dm_menu_diag_note(char *out, int cap) { if (cap > 0) snprintf(out, (size_t)cap, "Logs only"); }
__attribute__((weak)) void dm_menu_radv_note(int index, char *out, int cap) {
    (void)index;
    snprintf(out, (size_t)cap, "RADV only");
}
static int ov_flag_item(int item) { return ov_radv_flag_index(item) >= 0; }
static void ov_menu_panel(const ov_canvas *root, int st, int scroll) {
    const ov_canvas *cv=root;
    float p[4] = {0, 0, (float)cv->w, (float)cv->h}, r[4], v[4];
    ov_settings_view(p,v);ov_settings_row(p,0,0,0,r);
    float rh = r[3], rw = r[2], gap = rh * 0.28f, sh = rh * 0.52f, sw = sh * 1.65f;
    int tab = ((unsigned)st >> 29) & 3, sel = (st >> 4 & 15) - 1, op = st >> 9 & 127;
    int page = ov_menu_page(st, tab);
    scroll=ov_settings_clamp(page,scroll);
    // Draw partially visible rows in a bounded subcanvas. Text, controls and
    // antialiasing share its clip; header, tab bar and Resume cannot be overdrawn.
    uint32_t top=(uint32_t)ceilf(v[1]),bottom=(uint32_t)floorf(v[1]+v[3]);
    ov_canvas body=*root;body.y0+=top;body.h=bottom>top?bottom-top:0;
    const float row_scale=rh*0.235f/PF_CAP, small_scale=rh*0.185f/PF_CAP;
    float tab_scale=small_scale;
    for(int t=0;t<OVM_TABS;t++)tab_scale=fminf(tab_scale,m3_fit_scale(OVM_TAB_NAMES[t],small_scale,rw/OVM_TABS-rh*0.22f));
    cv_rrect(cv,0,0,p[2],p[3],rh*0.48f,C_BG);
    const char *title=page==OVM_OUTPUT_PAGE?"Output resolution":page==OVM_BC_PAGE?"Selective BC decode":page==OVM_FLAGS_PAGE?"RADV test flags":page==OVM_DIAG_TAB?"Diagnostics":"Game settings";
    const char *subtitle="PAUSED";
    float title_y=r[1]*0.53f, title_size=rh*0.32f/PF_CAP;
    float status_size=small_scale*0.86f;
    float title_room=rw-rh*0.64f-m3_text_w(subtitle,status_size);
    m3_bounded_text(cv,r[0]+rh*0.18f,title_y,title,title_size,title_room,0,M3_ON_SURFACE);
    m3_text(cv,r[0]+rw-rh*0.18f-m3_text_w(subtitle,status_size),title_y,subtitle,status_size,M3_VARIANT);
    for (int row = 0; row < OVM_ROWS; row++) {
        cv=root;
        int it=ov_menu_item(page,row);
        if(it<0||!ov_settings_row(p,page,row,scroll,r))continue;
        int fixed=row==0||row==OVM_ROWS-1;
        if(!fixed){
            if(!body.h||r[1]+r[3]<=v[1]||r[1]>=v[1]+v[3])continue;
            cv=&body;r[1]-=top;
        }
        float is=row_scale;
        float cy=r[1]+rh/2,x1=r[0]+rw-rh*0.15f;
        if (row == sel) cv_rrect(cv, r[0], r[1] + rh * 0.08f, r[0] + rw, r[1] + rh * 0.92f, rh * 0.14f, C_HI);
        if (it == OVM_TAB) {
            // Primary tabs, a tonal active container and a separate indicator.
            float th = rh * 0.73f, tw = rw / OVM_TABS, inset = rh * 0.07f;
            if (row == sel) cv_rrect(cv,r[0],cy-th/2-rh*0.04f,r[0]+rw,cy+th/2+rh*0.04f,th/2,M3_PRIMARY);
            cv_rrect(cv, r[0]+(row==sel?1:0), cy-th/2, r[0]+rw-(row==sel?1:0), cy+th/2, th/2, M3_SURFACE);
            cv_rrect(cv, r[0]+tab*tw+inset, cy-th/2+inset, r[0]+(tab+1)*tw-inset, cy+th/2-inset, th/2-inset, M3_SECONDARY);
            for (int k=0;k<OVM_TABS;k++) {
                const char *label=OVM_TAB_NAMES[k];
                m3_text(cv,r[0]+k*tw+(tw-m3_text_w(label,tab_scale))/2,cy-rh*0.02f,label,tab_scale,k==tab?M3_ON_SECONDARY:M3_VARIANT);
            }
            float cx=r[0]+(tab+0.5f)*tw, line=fmaxf(1,rh*0.045f);
            cv_rrect(cv,cx-tw*0.17f,cy+th*0.36f,cx+tw*0.17f,cy+th*0.36f+line,line/2,M3_PRIMARY);
            continue;
        }
        if (it == OVM_RESUME) {
            float b[4] = {r[0]+rh*0.12f, r[1]+rh*0.12f, rw-rh*0.24f, rh*0.76f};
            cv_button_scaled(cv,b,"Resume game",1,row==sel,row_scale);
            continue;
        }
        float x0 = r[0]+rh*0.18f;
        if (row != sel) cv_rrect(cv,r[0],r[1]+rh*0.055f,r[0]+rw,r[1]+rh*0.945f,rh*0.18f,M3_HIGH);
        const char *label = OVM_LABELS[it];
        int budget_only = it==OVM_RATE && !dm_menu_rate_supported() &&
            dm_menu_rs_live() && dm_menu_rs_mode()==NX_RS_ADAPTIVE;
        if (budget_only) label = "Adaptive target";
        if (it == OVM_DRS) label = "Internal Resolution";
        if (it == OVM_DRS_NOW && dm_menu_rs_live()) label = "Recorded scale";
        if (it == OVM_RS_MAX && dm_menu_rs_mode()==NX_RS_FIXED) label = "Fixed Scale";
        const float label_right=r[0]+rw*0.43f, control_left=r[0]+rw*0.47f;
        if(it==OVM_FG_FIXED || it==OVM_FG_PRESET)x0+=rh*.13f;
        if(it==OVM_FG_FLOW && dm_menu_fg_flow()<=0){
            char last[80];dm_fg_menu_label(&g_menu_fg,last,sizeof last);
            m3_bounded_text(cv,x0,cy-rh*.17f,label,is,label_right-x0,0,M3_ON_SURFACE);
            m3_bounded_text(cv,x0,cy+rh*.19f,last,small_scale*.78f,label_right-x0,0,M3_VARIANT);
        }else m3_bounded_text(cv,x0,cy,label,is,label_right-x0,0,M3_ON_SURFACE);
        if (it == OVM_FG_FLOW) {
            const char *const seg[]={"Fixed","Adaptive","Auto"};
            int cur=dm_fg_flow_mode(dm_menu_fg_flow());float left,right;
            ov_settings_flow_track(r,&left,&right);
            float hh=rh*.60f,w=(right-left)/3,ss=small_scale;
            for(int k=0;k<3;k++)ss=fminf(ss,m3_fit_scale(seg[k],small_scale,w*.84f));
            cv_rrect(cv,left,cy-hh/2,right,cy+hh/2,hh/2,C_OFF);
            cv_rrect(cv,left+cur*w,cy-hh/2,left+(cur+1)*w,cy+hh/2,hh/2,M3_SECONDARY);
            for(int k=0;k<3;k++)m3_text(cv,left+k*w+(w-m3_text_w(seg[k],ss))/2,cy,seg[k],ss,k==cur?M3_ON_SECONDARY:C_DIM);
        } else if (it == OVM_OPACITY || it == OVM_FSR_SHARP || it == OVM_DRS_MIN || it==OVM_RS_MAX || it==OVM_FG_FIXED) {   // touch/controller slider: opacity, FSR sharpness, or minimum true render scale
            int value = it == OVM_OPACITY ? op : it == OVM_DRS_MIN ? dm_menu_drs_min() : it==OVM_RS_MAX?dm_menu_rs_max():it==OVM_FG_FIXED?dm_menu_fg_flow():dm_rcas_saved_strength();
            int slider_disabled = it == OVM_FSR_SHARP && !dm_rcas_enabled();
            float t[3]; ov_settings_track(r,t); float f = it == OVM_OPACITY ? (float)(value - OV_OPACITY_MIN) / (OV_OPACITY_MAX - OV_OPACITY_MIN) : (it == OVM_DRS_MIN || it==OVM_RS_MAX) ? nx_rs_slider_fraction(value) : it==OVM_FG_FIXED?(float)(value-25)/75.0f:(float)value / 100.0f, th = fmaxf(1, rh * 0.09f), kr = fminf(rh * 0.13f,rw*0.035f);
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            cv_rrect(cv, t[0], t[1] - th / 2, t[0] + t[2], t[1] + th / 2, th / 2, slider_disabled ? C_OFF : M3_SECONDARY);
            if (!slider_disabled && f * t[2] >= th) cv_rrect(cv, t[0], t[1] - th / 2, t[0] + f * t[2], t[1] + th / 2, th / 2, M3_PRIMARY);
            cv_disc(cv, t[0] + f * t[2], t[1], kr, slider_disabled ? C_DIM : M3_PRIMARY);
            char v[8]; snprintf(v,sizeof v,"%d%%",value);
            m3_bounded_text(cv,x1,cy,v,small_scale,x1-t[0]-t[2]-kr-rw*0.025f,1,slider_disabled ? C_DIM : M3_ON_SURFACE);
        } else if (it == OVM_EXPORT && (st >> 20 & 15) != OVX_IDLE) {   // the export's outcome in place of its button: its name, or why there is none
            char nm[64], v[80]; int x = dm_save_note(nm, sizeof nm);
            snprintf(v, sizeof v, "%s", x == OVX_BUSY ? "Exporting..." : x == OVX_DONE ? nm : x == OVX_NOSAVE ? "No save yet" : "Failed");
            m3_bounded_text(cv,x1,cy,v,small_scale,x1-control_left,1,x==OVX_FAILED?M3_ERROR:M3_ON_SURFACE);
        } else if (page == OVM_OUTPUT_PAGE && ov_output_preset(it)>=0) {
            const char *status=dm_recon_output_height()==ov_output_preset(it)?"Selected":">";
            m3_text(cv,x1-m3_text_w(status,is),cy,status,is,M3_PRIMARY);
        } else if (it==OVM_OUTPUT_BACK) {
            m3_text(cv,x1-m3_text_w(">",is),cy,">",is,M3_PRIMARY);
        } else if ((it==OVM_DRS && dm_menu_rs_live()) || it == OVM_OUTPUT_HEIGHT || it == OVM_OUTPUT_CUSTOM || it == OVM_FSR || it == OVM_FG_MULT || it == OVM_FG_PRESET || it == OVM_DRIVER || it == OVM_RATE || it == OVM_DISPLAY_PACING || it == OVM_DRS_NOW || it == OVM_DRS_HOOK || it == OVM_DIAG_STATUS || it==OVM_DIAG_SNAPSHOT || it==OVM_DIAG_DELAY || ov_flag_item(it)) {
            char value[128];
            if (it==OVM_DRS) {
                int mode=dm_menu_rs_mode();
                snprintf(value,sizeof value,"%s",mode==NX_RS_FIXED?"Fixed":mode==NX_RS_ADAPTIVE?"Adaptive":"Off");
            } else if (it == OVM_OUTPUT_HEIGHT || it == OVM_OUTPUT_CUSTOM) {
                int height = dm_recon_output_height();
                if (it == OVM_OUTPUT_CUSTOM) {
                    if (!height) snprintf(value, sizeof value, "< Set 1080p >");
                    else snprintf(value, sizeof value, "< %dp >", height);
                } else if (!height) snprintf(value, sizeof value, "Auto (display)");
                else snprintf(value, sizeof value, "%dp", height);
            } else if (it == OVM_FSR) {
                snprintf(value, sizeof value, "%s", spatial_mode_name(dm_spatial_mode()));
            } else if (it == OVM_FG_MULT) snprintf(value, sizeof value, "%dx", dm_menu_fg_mult());
            else if (it == OVM_FG_PRESET) {
                dm_fg_flow_range range=dm_fg_flow_bounds(dm_menu_fg_flow());
                snprintf(value,sizeof value,"%s (%u-%u%%)",range.name,range.min,range.max);
            } else if (it == OVM_DISPLAY_PACING) {
                snprintf(value, sizeof value, "%s", dm_pacing_name(dm_menu_display_pacing()));
            } else if (it == OVM_RATE) {
                if (!budget_only && !dm_menu_rate_supported()) snprintf(value, sizeof value, "Unavailable");
                else if (dm_menu_rate() == -1) snprintf(value, sizeof value, "Unlocked");
                else if (dm_menu_rate() == 0) snprintf(value, sizeof value, "Profile");
                else snprintf(value, sizeof value, "%d FPS", dm_menu_rate());
            } else if (it == OVM_DRS_NOW) {
                if (dm_menu_rs_live()) {
                    unsigned recorded=dm_menu_rs_recorded(),passes=nx_rs_recorded_passes(recorded);
                    if (dm_gl_rs_percent()) snprintf(value,sizeof value,"%u%% GL window",nx_rs_percent(recorded));
                    else if (passes) snprintf(value,sizeof value,"%u%% / %u passes",nx_rs_percent(recorded),passes);
                    else snprintf(value,sizeof value,"No scaled passes");
                } else if (!dm_menu_drs_supported()) snprintf(value, sizeof value, "Unavailable");
                else snprintf(value, sizeof value, "%d%%", dm_menu_drs_actual());
            } else if (it == OVM_DRS_HOOK) {
                snprintf(value, sizeof value, "%s", dm_menu_rs_live()?"Vulkan renderer":"Unavailable");
            } else if (it == OVM_DIAG_STATUS) dm_menu_diag_note(value, sizeof value);
            else if(it==OVM_DIAG_SNAPSHOT || it==OVM_DIAG_DELAY)dm_menu_diag_option(it==OVM_DIAG_DELAY,value,sizeof value);
            else if (ov_flag_item(it)) dm_menu_radv_note(ov_radv_flag_index(it), value, sizeof value);
            else snprintf(value, sizeof value, "%s", dm_vk_driver_status());
            const int action = it==OVM_DRS || it == OVM_DRIVER || it == OVM_OUTPUT_HEIGHT || it == OVM_OUTPUT_CUSTOM || it == OVM_FSR || it == OVM_FG_MULT || it == OVM_FG_PRESET || it == OVM_RATE || it == OVM_DISPLAY_PACING || it==OVM_DIAG_SNAPSHOT || it==OVM_DIAG_DELAY || ov_flag_item(it);
            float trailing=action?m3_text_w(">",small_scale)+rh*0.16f:0;
            if (it==OVM_FSR || it==OVM_OUTPUT_HEIGHT) {
                char last[80];
                dm_recon_menu_label(&g_menu_recon,it==OVM_OUTPUT_HEIGHT,last,sizeof last);
                m3_bounded_text(cv,x1-trailing,cy-rh*0.17f,value,small_scale,x1-control_left-trailing,1,M3_PRIMARY);
                m3_bounded_text(cv,x1-trailing,cy+rh*0.19f,last,small_scale*0.78f,x1-control_left-trailing,1,M3_VARIANT);
            } else m3_bounded_text(cv,x1-trailing,cy,value,small_scale,x1-control_left-trailing,1,action?M3_PRIMARY:M3_VARIANT);
            if(action)m3_text(cv,x1-m3_text_w(">",small_scale),cy,">",small_scale,M3_VARIANT);
        } else if (OVM_BUTTONS[it]) {   // a button
            float bw=fminf(x1-control_left,rh*2.45f), b[4]={x1-bw,cy-rh*0.31f,bw,rh*0.62f};
            cv_button_scaled(cv,b,OVM_BUTTONS[it],0,0,small_scale);
        } else if (it == OVM_MODE || it == OVM_PAD) {   // two segments, the current one filled: handheld (performance) | docked (resolution); by position | by label
            const char *const *seg = it == OVM_MODE ? OVM_MODES : OVM_PADS; int cur = it == OVM_MODE ? st >> 2 & 1 : st >> 28 & 1;
            float hh=rh*0.60f,segw=(x1-control_left)/2,x0=x1-2*segw;
            float ss=fminf(m3_fit_scale(seg[0],small_scale,segw*0.84f),m3_fit_scale(seg[1],small_scale,segw*0.84f));
            cv_rrect(cv, x0, cy - hh / 2, x1, cy + hh / 2, hh / 2, C_OFF);
            cv_rrect(cv, x0 + cur * segw, cy - hh / 2, x0 + (cur + 1) * segw, cy + hh / 2, hh / 2, M3_SECONDARY);
            for (int k = 0; k < 2; k++) m3_text(cv,x0+k*segw+(segw-m3_text_w(seg[k],ss))/2,cy,seg[k],ss,k==cur?M3_ON_SECONDARY:C_DIM);
        } else {   // a switch
            int on = it == OVM_RCAS ? dm_rcas_enabled() : it == OVM_VIVID ? dm_vivid_enabled() : it == OVM_DRS ? dm_menu_drs_enabled() : (st >> (it == OVM_OVERLAY ? 0 : it == OVM_RUMBLE ? 1 : it == OVM_FG ? 19 : 3) & 1);
            float sx0 = x1 - sw;
            float edge=fmaxf(1,sh*0.07f);
            cv_rrect(cv,sx0,cy-sh/2,x1,cy+sh/2,sh/2,on?M3_PRIMARY:M3_OUTLINE);
            if (!on) cv_rrect(cv,sx0+edge,cy-sh/2+edge,x1-edge,cy+sh/2-edge,sh/2-edge,M3_HIGH);
            cv_disc(cv,on?x1-sh/2:sx0+sh/2,cy,sh*(on?0.36f:0.24f),on?M3_ON_PRIMARY:M3_OUTLINE);
            const char *word = it == OVM_FG && !dm_menu_fg_has_dll() ? "Need DLL" :
                               it == OVM_DRS && !dm_menu_drs_supported() ? "Unavailable" : on ? "ON" : "OFF";
            m3_bounded_text(cv,sx0-gap,cy,word,small_scale,sx0-gap-control_left,1,on?M3_PRIMARY:C_DIM);
        }
    }
    int count=ov_settings_count(page);
    if(count>OV_SETTINGS_VIEW_ROWS){
        float height=v[3]*OV_SETTINGS_VIEW_ROWS/count;
        float y=v[1]+(v[3]-height)*scroll/ov_settings_max(page);
        float x=v[0]+v[2]+rh*0.06f, w=fmaxf(1,rh*0.045f);
        cv_rrect(root,x,y,x+w,y+height,w/2,M3_OUTLINE);
    }
}
// The layout editor's toolbar and prompt (overlay_layout.h ov_ed_*), at half the window's scale in the raster's panel rectangle: the toolbar at its top, the
// prompt under it (gfx_vk_present.c ov_render draws each where overlay_layout.h puts it)
static void ov_ed_rects_for(float W, float H, float pw, float ph, float tb[4], float pr[4]) {
    float a[4], b[4]; ov_ed_rect(W, H, a); ov_ed_prompt_rect(W, H, b);
    tb[0] = 0; tb[1] = 0; tb[2] = fminf(a[2] / 2, pw); tb[3] = a[3] / 2;
    pr[0] = 0; pr[1] = tb[3] + 2; pr[2] = fminf(b[2] / 2, pw); pr[3] = fminf(b[3] / 2, ph - pr[1]);
}
static void ov_ed_rects(float tb[4], float pr[4]) { ov_ed_rects_for((float)g_sext.width, (float)g_sext.height, (float)g_ov.pw, (float)g_ov.ph, tb, pr); }
static const char *ov_ctl_name(const ov_ctl *c) {
    return c->kind == OV_STICK_L ? "Left stick" : c->kind == OV_STICK_R ? "Right stick" : c->kind == OV_DPAD ? "D-pad" : c->kind == OV_MENU ? "Menu button"
         : !strcmp(c->label, "-") ? "Minus" : !strcmp(c->label, "+") ? "Plus" : c->label;
}
static void ov_edit_panel(const ov_canvas *cv, int st, float W, float H) {
    float tb[4], pr[4]; ov_ed_rects_for(W, H, (float)cv->w, (float)cv->h, tb, pr);
    int held = (st >> 4 & 15) - 1, sel = (st >> 8 & 255) - 1;
    static const char *const words[OVE_ALL] = {"-", "+", "Reset", "Cancel", "Save", "Snap to grid: Off", "Hide", "Discard", "Keep editing"};
    cv_rrect(cv, tb[0], tb[1], tb[0] + tb[2], tb[1] + tb[3], tb[3] * 0.14f, C_BG);
    char hint[96]; int hid = (st & OVE_SEL_HIDDEN) != 0, can_hide = sel >= 0 && sel < OV_N && OV_CTLS[sel].kind != OV_MENU;
    if (sel >= 0 && sel < OV_N && hid) snprintf(hint, sizeof hint, "%s: hidden, Show", ov_ctl_name(&OV_CTLS[sel]));
    else if (sel >= 0 && sel < OV_N) snprintf(hint, sizeof hint, "%s: drag, pinch, - +", ov_ctl_name(&OV_CTLS[sel]));   // (short: 2x-scale letters on a phone)
    else snprintf(hint, sizeof hint, "Drag to move, pinch to resize");
    int hs = (int)fmaxf(1, roundf(tb[3] * 0.11f / PF_CAP)); while (hs > 1 && m3_text_w(hint, hs) > tb[2] * 0.94f) hs--;
    m3_text(cv, tb[0] + (tb[2] - m3_text_w(hint, hs)) / 2, tb[1] + tb[3] * 0.14f, hint, hs, sel >= 0 ? M3_ON_SURFACE : C_DIM);
    for (int i = 0; i < OVE_N; i++) { float b[4]; ov_ed_button(i, tb, b); int grid = i == OVE_GRID && (st & OVE_GRID_ON);
        if (i == OVE_HIDE && !can_hide) { cv_rrect(cv, b[0], b[1], b[0] + b[2], b[1] + b[3], b[3] * 0.3f, C_OFF); int ws = (int)fmaxf(1, roundf(b[3] * 0.45f / 7));
            while (ws > 1 && m3_text_w(words[i], ws) > b[2] * 0.9f) ws--; m3_text(cv, b[0] + (b[2] - m3_text_w(words[i], ws)) / 2, b[1] + b[3] / 2, words[i], ws, C_DIM); continue; }   // nothing to hide
        cv_button(cv, b, i == OVE_HIDE && hid ? "Show" : grid ? "Snap to grid: On" : words[i], i == OVE_SAVE || grid || (i == OVE_HIDE && hid), i == held); }
    if (!(st & 1)) return;
    cv_rrect(cv, pr[0], pr[1], pr[0] + pr[2], pr[1] + pr[3], pr[3] * 0.10f, C_BG);
    const char *q = "Discard your changes?"; int qs = (int)fmaxf(1, roundf(pr[3] * 0.13f / PF_CAP)); while (qs > 1 && m3_text_w(q, qs) > pr[2] * 0.9f) qs--;
    m3_text(cv, pr[0] + (pr[2] - m3_text_w(q, qs)) / 2, pr[1] + pr[3] * 0.27f, q, qs, M3_ON_SURFACE);
    for (int i = OVE_DISCARD; i <= OVE_KEEP; i++) { float b[4]; ov_ed_button(i, pr, b); cv_button(cv, b, words[i], i == OVE_DISCARD, i == held); }
}
// The save picker (overlay_layout.h OVS_*): the menu panel's rows, as front_player.c fills them (dm_save_rows); letters as the menu's (notes a little smaller),
// each kind of row at one size: the largest at which all its rows' two texts fit
static void ov_save_panel(const ov_canvas *cv, int st) {
    ov_srow rows[OVM_ROWS]; if (!dm_save_rows(rows)) return;
    float p[4] = {0, 0, (float)cv->w, (float)cv->h}, r[4]; ov_menu_rowrect(p, 0, r);
    float rh = r[3], rw = r[2], gap = rh * 0.35f, room = rw - rh * 0.3f; int sel = (st >> 4 & 15) - 1, is0 = (int)fmaxf(1, roundf(rh * 0.30f / PF_CAP)), size[OVS_BACK + 1];
    for (int k = 0; k <= OVS_BACK; k++) size[k] = k == OVS_NOTE ? (int)fmaxf(1, roundf(is0 * 0.8f)) : is0;
    for (int row = 0; row < OVM_ROWS; row++) { const ov_srow *q = &rows[row]; int *s = &size[q->style];
        while (*s > 1 && m3_text_w(q->left, *s) + (q->right[0] ? gap + m3_text_w(q->right, *s) : 0) > room) --*s; }
    cv_rrect(cv, 0, 0, p[2], p[3], rh * 0.48f, C_BG);
    for (int row = 0; row < OVM_ROWS; row++) {
        const ov_srow *q = &rows[row]; ov_menu_rowrect(p, row, r); float cy = r[1] + rh / 2, x0 = r[0] + rh * 0.15f, x1 = r[0] + rw - rh * 0.15f;
        if (q->style == OVS_EMPTY) continue;
        int is = size[q->style];
        if (row == sel) cv_rrect(cv, r[0], r[1] + rh * 0.08f, r[0] + rw, r[1] + rh * 0.92f, rh * 0.14f, C_HI);
        if (q->style == OVS_BACK) { cv_rrect(cv, r[0], r[1], r[0] + rw, r[1] + 1, 0.5f, C_LINE); m3_text(cv, r[0] + (rw - m3_text_w(q->left, is)) / 2, cy, q->left, is, M3_PRIMARY); continue; }
        if (q->style == OVS_BUTTON) { float bw = fminf(rw, m3_text_w(q->left, is) + 4 * gap), b[4] = {r[0] + (rw - bw) / 2, cy - rh * 0.34f, bw, rh * 0.68f}; cv_button(cv, b, q->left, 1, row == sel); continue; }
        m3_text(cv, x0, cy, q->left, is, q->style == OVS_TITLE || row == sel ? M3_ON_SURFACE : C_DIM);
        if (q->right[0]) m3_text(cv, x1 - m3_text_w(q->right, is), cy, q->right, is, C_DIM);
        if (q->style == OVS_TITLE) cv_rrect(cv, r[0], r[1] + rh - 1, r[0] + rw, r[1] + rh, 0.5f, C_LINE);
    }
}
static void ov_panel(int st, int scroll) {   // the pause menu, the text entry or the layout editor, for menu state st (dm_menu_state), into the panel's rows of the upload buffer
    ov_canvas cv = {g_ov.px, g_ov.w, 0, g_ov.h + g_ov.sh, g_ov.pw, g_ov.ph};
    for (uint32_t y = 0; y < g_ov.ph; y++) memset(g_ov.px + 4 * ((size_t)(cv.y0 + y) * g_ov.w), 0, (size_t)g_ov.pw * 4);
    if (st >> 16 & 1) ov_text_panel(&cv);   // a text entry is open (dm_menu_state)
    else if (st & OVE_ST) ov_edit_panel(&cv, st, (float)g_sext.width, (float)g_sext.height);
    else if (st & OVS_ST) ov_save_panel(&cv, st);
    else ov_menu_panel(&cv, st, scroll);
}
// The phone window uses the same menu raster as Vulkan, independently of the external swapchain.
JNIEXPORT jint JNICALL Java_org_nx2a_ExternalActivity_externalMenuState(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_menu_state(); }
JNIEXPORT jfloatArray JNICALL Java_org_nx2a_ExternalActivity_externalMenuGeometry(JNIEnv *env, jclass cls, jint W, jint H) {
    (void)cls;
    jfloat geometry[5]; ov_menu_rect((float)W,(float)H,geometry); geometry[4]=ov_menu_scale();
    jfloatArray out=(*env)->NewFloatArray(env,5);
    if (out) (*env)->SetFloatArrayRegion(env,out,0,5,geometry);
    return out;
}
JNIEXPORT jint JNICALL Java_org_nx2a_ExternalActivity_externalMenuScroll(JNIEnv *env,jclass cls) { (void)env;(void)cls;return dm_menu_scroll_units(); }
static jintArray external_menu_pixels(JNIEnv *env, jclass cls, jint W, jint H, jint st, jint scroll) {
    (void)cls;
    if (W <= 0 || H <= 0 || W > 8192 || H > 8192 || st < 0) return NULL;
    float r[4]; ov_menu_rect((float)W, (float)H, r);
    uint32_t w = (uint32_t)(r[2] / 2) + 1, h = (uint32_t)(r[3] / 2) + 1, maxw = (uint32_t)W / 2;
    if (w > maxw) w = maxw;
    if (!w || !h || (size_t)w * h > 16 * 1024 * 1024) return NULL;
    uint8_t *pixels = calloc((size_t)w * h, 4); if (!pixels) return NULL;
    ov_canvas cv = {pixels, w, 0, 0, w, h};
    if (st & 0x10000) ov_text_panel(&cv);
    else if (st & OVE_ST) ov_edit_panel(&cv, st, (float)W, (float)H);
    else if (st & OVS_ST) ov_save_panel(&cv, st);
    else ov_menu_panel(&cv, st, scroll);
    size_t count = (size_t)w * h; jint *argb = malloc((count + 2) * sizeof *argb);
    if (!argb) { free(pixels); return NULL; }
    argb[0] = (jint)w; argb[1] = (jint)h;
    for (size_t i = 0; i < count; i++) { uint8_t *p = pixels + i * 4; argb[i + 2] = (jint)((uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]); }
    jintArray out = (*env)->NewIntArray(env, (jsize)(count + 2));
    if (out) (*env)->SetIntArrayRegion(env, out, 0, (jsize)(count + 2), argb);
    free(argb); free(pixels); return out;
}
// Retain the legacy JNI entrypoint for already-exported game shells.
JNIEXPORT jintArray JNICALL Java_org_nx2a_ExternalActivity_externalMenuPixels(JNIEnv *env,jclass cls,jint W,jint H,jint st) {
    return external_menu_pixels(env,cls,W,H,st,dm_menu_scroll_units());
}
JNIEXPORT jintArray JNICALL Java_org_nx2a_ExternalActivity_externalMenuPixelsScrolled(JNIEnv *env,jclass cls,jint W,jint H,jint st,jint scroll) {
    return external_menu_pixels(env,cls,W,H,st,scroll);
}
static void ov_raster(uint8_t *px, uint32_t w, uint32_t h, uint32_t sh) {
    memset(px, 0, (size_t)w * (h + sh) * 4);
    int ts = h > 600 ? 3 : 2;
    for (int i = 0; i < OV_N && g_tt[g_ov.lay].ready != 1; i++) {   // (with a theme the controls are its sprites: the static layer stays empty)
        const ov_ctl *c = &OV_CTLS[i]; float b[4]; ov_box(c, (float)w, (float)h, b);
        if (c->kind == OV_MENU || ov_off(c)) continue;   // a sprite only; hidden by the player (the editor's open and close rasterize again)
        if (c->kind == OV_DPAD) {
            for (int k = 0; k < 4; k++) { float ox, oy, dr; ov_dpad_dir(k, &ox, &oy, &dr); ov_circle(px, w, h, b[0] + ox * b[2], b[1] + oy * b[2], dr * b[2], 2.5f); }
            continue;
        }
        if (ov_round(c)) ov_circle(px, w, h, b[0], b[1], b[2], c->kind == OV_BUTTON ? 2.5f : 3.0f);
        else ov_box_ring(px, w, h, c, b, 2.5f);
        int ls = ts; while (ls > 1 && PF_CAP * ls > fminf(b[2], b[3])) ls--;   // smaller on a small button (-, +)
        if (c->label[0]) ov_text(px, w, h, b[0], b[1], c->label, ls);
    }
    ov_canvas strip = {px, w, 0, 0, w, h + sh};
    for (int i = 0; i < SP_N; i++) {   // the sprites (the knobs are drawn only as sprites, where the finger has them)
        float x = g_ov.sp[i][0], y = g_ov.sp[i][1], r = g_ov.sp[i][2], b[4] = {x, y, r, g_ov.sp[i][3]}; if (!r) continue;
        if (i == SP_DISC) cv_disc(&strip, x, y, r, C_WHITE);
        else if (i == SP_BLACK || i == SP_WHITE || i == SP_ACCENT) { static const uint8_t k[4] = {0, 0, 0, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, i == SP_BLACK ? k : i == SP_WHITE ? C_WHITE : C_ACCENT); }
        else if (OV_CTLS[i].kind == OV_MENU) ov_menu_icon(&strip, &OV_CTLS[i], b);
        else if (OV_CTLS[i].kind == OV_BUTTON) cv_box(&strip, &OV_CTLS[i], b, fminf(b[2], b[3]) * 0.07f, C_WHITE);   // inset as the disc's 0.93
        else ov_circle(px, w, h + sh, x, y, r, 2.5f);
    }
}
typedef struct { float pos[4], uv[4], alpha; } ov_quad;
static void ov_draw(VkCommandBuffer cb, const ov_quad *q) { vkCmdPushConstants(cb, g_ov.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof *q, q); vkCmdDraw(cb, 6, 1, 0, 0); }
static void ov_rect(VkCommandBuffer cb, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float alpha) {   // screen pixels, texels
    float W = (float)g_sext.width, H = (float)g_sext.height, tw = (float)g_ov.w, th = (float)(g_ov.h + g_ov.sh + g_ov.ph + g_ov.gh);
    ov_quad q = {{x0 / W * 2 - 1, y0 / H * 2 - 1, x1 / W * 2 - 1, y1 / H * 2 - 1}, {u0 / tw, v0 / th, u1 / tw, v1 / th}, alpha}; ov_draw(cb, &q);
}
static void ov_sprite(VkCommandBuffer cb, int i, float sx, float sy, float r, float alpha) {   // sprite i centred on screen pixel (sx, sy), r screen pixels in half width
    float k = r / g_ov.sp[i][2], hx = g_ov.sp[i][2] + 3, hy = g_ov.sp[i][3] + 3;
    ov_rect(cb, sx - hx * k, sy - hy * k, sx + hx * k, sy + hy * k, g_ov.sp[i][0] - hx, g_ov.sp[i][1] - hy, g_ov.sp[i][0] + hx, g_ov.sp[i][1] + hy, alpha);
}
// The theme's sprites (overlay_layout.h ov_tsprite): the design's CSS pixels scaled by the window's height over the design's (and dm_overlay_scale), each at its
// offset from its control's centre. Decorations first, then each control in the table's order: a held button, d-pad direction or stick in its held sprite,
// a stick's knob where the finger has it (as far as the design lets it travel); the menu button last (ov_theme_menu), over everything
static void ov_tsp(VkCommandBuffer cb, const ov_theme *t, const ov_tsprite *s, float cx, float cy, float k, float alpha) {
    float W = (float)g_sext.width, H = (float)g_sext.height, x0 = cx + s->ox * k, y0 = cy + s->oy * k, x1 = x0 + s->w / t->scale * k, y1 = y0 + s->h / t->scale * k;
    ov_quad q = {{x0 / W * 2 - 1, y0 / H * 2 - 1, x1 / W * 2 - 1, y1 / H * 2 - 1}, {s->u / t->w, s->v / t->h, (s->u + s->w) / t->w, (s->v + s->h) / t->h}, alpha}; ov_draw(cb, &q);
}
static float ov_glow(int64_t t, int64_t now) {   // a held button's glow: bright at the press, fading to a steady one
    if (!t) return 0;
    float f = (float)(now - t) / OV_FLASH_NS; return f >= 1 ? 0.22f : 0.22f + 0.48f * (1 - f) * (1 - f);
}
static _Atomic uint64_t g_fps_frames;   // accepted output presents: source plus generated, excluding menu redraws
// The frame rate counter: the game's frames shown per second, measured over half a second, in the window's top left corner on a dark block
static float ov_fps_cell(void) {   // a character cell's width in texels: the widest advance of OV_FPS_CHARS (8 columns: A, O, T), a clear texel each side
    static int adv;
    if (!adv) for (const char *c = OV_FPS_CHARS; *c; c++) { char one[2] = {*c, 0}; int a = pf_width(dm_overlay_font(), one); if (a > adv) adv = a; }
    return (float)adv * g_ov.gs + 2;
}
static unsigned ov_fps_cols(unsigned w) {
    unsigned cols = (unsigned)(w / ov_fps_cell());
    return cols ? cols : 1;
}
static unsigned ov_fps_height(void) { return PF_CAP * g_ov.gs + 4; }
static void ov_fps_glyphs(void) {
    ov_canvas cv = {g_ov.px, g_ov.w, 0, g_ov.h + g_ov.sh + g_ov.ph, g_ov.w, g_ov.gh};
    unsigned cols = ov_fps_cols(g_ov.w);
    for (unsigned i = 0; i < strlen(OV_FPS_ATLAS); i++) {
        char one[2] = {OV_FPS_ATLAS[i], 0};
        cv_text(&cv, (i % cols) * ov_fps_cell() + 1 + g_ov.gs * 0.5f,
                (i / cols + 0.5f) * ov_fps_height(), one, (int)g_ov.gs,
                i < strlen(OV_FPS_CHARS) ? C_WHITE : C_HOT);
    }
}
__attribute__((weak)) void dm_android_temps(int *soc, int *bat) { (void)soc; (void)bat; }   // (front_android.c; absent in other builds)
static void ov_fps(VkCommandBuffer cb, int64_t now) {   // one value a row: FPS, then the chip's and the battery's temperature where the device gives them
    static uint64_t n0, epoch; static int64_t t0; static int fps = -1;
    static dm_display_rate display;
    uint64_t n = atomic_load(&g_fps_frames);
    if (epoch != g_display_epoch || !t0 || now - t0 > 2000000000ll) {
        epoch = g_display_epoch; t0 = now; n0 = n; fps = -1; display=(dm_display_rate){0};
    } else if (now - t0 >= 500000000ll) {
        fps = (int)((double)(n - n0) * 1e9 / (double)(now - t0) + 0.5);
        t0 = now; n0 = n;
        // Overlay recording and feedback collection share the present owner.
        display=dm_display_rate_sample(&g_pres_ids,(uint64_t)now);
    }
    char rows[7][16]; int nr = 0, hot[7] = {0};
    if (display.valid) {
        snprintf(rows[nr++],16,"FPS %u",display.real+display.generated);
        snprintf(rows[nr++],16,"REAL %u",display.real);
        snprintf(rows[nr++],16,"GEN %u",display.generated);
    } else if (fps < 0) snprintf(rows[nr++], 16, "FPS --");
    else snprintf(rows[nr++], 16, "FPS EST %d", fps > 999 ? 999 : fps);
    dm_display_hz_label(&g_display, rows[nr++], sizeof rows[0]);
    snprintf(rows[nr++], 16, "%s%s", dm_display_status(&g_display),
             g_display.flexible ? " FLEX" : "");
    int soc = -1000, bat = -1000; dm_android_temps(&soc, &bat);   // front_android.c: the chip's hottest CPU / GPU zone and the battery, whole degrees C (-1000: not known)
    // red from where it is dangerously hot: the chip at 80 C (phones throttle hard in the high 80s), the battery at 45 C (Android's warnings and charging limits)
    if (soc > -100 && soc < 1000) { hot[nr] = soc >= 80; snprintf(rows[nr++], 16, "SOC %dC", soc); }
    if (bat > -100 && bat < 1000) { hot[nr] = bat >= 45; snprintf(rows[nr++], 16, "BAT %dC", bat); }
    float k = (float)g_sext.width / g_ov.w, cw = ov_fps_cell() * k, ch = (float)ov_fps_height() * k, m = (float)g_sext.height * 0.02f, pad = ch * 0.2f, lh = ch * 1.1f;
    float bx = g_ov.sp[SP_BLACK][0], by = g_ov.sp[SP_BLACK][1], gy = (float)(g_ov.h + g_ov.sh + g_ov.ph); size_t wmax = 0;
    for (int r = 0; r < nr; r++) if (strlen(rows[r]) > wmax) wmax = strlen(rows[r]);
    ov_rect(cb, m, m, m + ch * 0.5f + wmax * cw, m + 2 * pad + ch + (nr - 1) * lh, bx - 2, by - 2, bx + 2, by + 2, 0.45f);
    unsigned cols = ov_fps_cols(g_ov.w);
    for (int r = 0; r < nr; r++) {
        float x = m + ch * 0.25f, y = m + pad + r * lh;
        const char *chars = hot[r] ? OV_FPS_HOT : OV_FPS_CHARS;
        for (int i = 0; rows[r][i]; i++, x += cw) {
            const char *c = strchr(chars, rows[r][i]); if (!c || rows[r][i] == ' ') continue;
            unsigned glyph = (unsigned)(c - chars) + (hot[r] ? strlen(OV_FPS_CHARS) : 0);
            float u = (glyph % cols) * ov_fps_cell(), v = gy + (glyph / cols) * ov_fps_height();
            ov_rect(cb, x, y, x + cw, y + ch, u, v, u + ov_fps_cell(), v + ov_fps_height(), 1);
        }
    }
}
static void ov_theme_draw(VkCommandBuffer cb, const ov_theme *t, float alpha) {   // (alpha: the player's opacity; each control at its own size factor)
    float W = (float)g_sext.width, H = (float)g_sext.height, k = H / t->dh * dm_overlay_scale(), b[4]; const ov_ctl *L = OV_LAYOUTS[t->layout];
    for (int j = 0; j < t->n; j++) if (t->sp[j].state == OVT_DECOR) { const ov_ctl *c = &L[t->sp[j].ctl]; if (ov_off(c) || (c->kind == OV_MENU && !dm_overlay_menu_visible())) continue; ov_box(c, W, H, b); ov_tsp(cb, t, &t->sp[j], b[0], b[1], k * ov_cscale(c), alpha); }
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i]; if (c->kind == OV_MENU || ov_off(c)) continue;
        ov_box(c, W, H, b); float kc = k * ov_cscale(c); int stick = c->kind == OV_STICK_L || c->kind == OV_STICK_R, held = c->kind != OV_DPAD && dm_overlay_pressed(i, 0) != 0;
        float kx = 0, ky = 0; if (stick) { dm_overlay_knob(c->kind == OV_STICK_R, &kx, &ky); kx *= t->travel * kc; ky *= t->travel * kc; }
        for (int j = 0; j < t->n; j++) {
            const ov_tsprite *s = &t->sp[j]; if (s->ctl != i || s->state == OVT_DECOR) continue;
            if (s->state == OVT_KNOB) { ov_tsp(cb, t, s, b[0] + kx, b[1] + ky, kc, alpha); continue; }
            int on = c->kind == OV_DPAD ? s->dir >= 0 && dm_overlay_pressed(i, OV_DPAD_BITS[s->dir]) != 0 : held;
            if (s->state == (on ? OVT_HELD : OVT_IDLE)) ov_tsp(cb, t, s, b[0], b[1], kc, alpha);
        }
    }
}
static void ov_theme_menu(VkCommandBuffer cb, const ov_theme *t, int i, float alpha) {
    const ov_ctl *c = &OV_LAYOUTS[t->layout][i]; float W = (float)g_sext.width, H = (float)g_sext.height, b[4]; ov_box(c, W, H, b);
    int held = dm_overlay_pressed(i, 0) != 0;
    for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == (held ? OVT_HELD : OVT_IDLE)) ov_tsp(cb, t, &t->sp[j], b[0], b[1], H / t->dh * dm_overlay_scale() * ov_cscale(c), alpha);
}
static void ov_block(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float alpha) {   // a solid rectangle in a block sprite's colour
    float bx = g_ov.sp[sp][0], by = g_ov.sp[sp][1]; ov_rect(cb, x0, y0, x1, y1, bx - 2, by - 2, bx + 2, by + 2, alpha);
}
static void ov_frame(VkCommandBuffer cb, int sp, const float b[4], float t, float alpha) {   // a rectangle's outline around a control's box (b: ov_box), t pixels thick
    float x0 = b[0] - b[2] - t, x1 = b[0] + b[2] + t, y0 = b[1] - b[3] - t, y1 = b[1] + b[3] + t;
    ov_block(cb, sp, x0, y0, x1, y0 + t, alpha); ov_block(cb, sp, x0, y1 - t, x1, y1, alpha); ov_block(cb, sp, x0, y0 + t, x0 + t, y1 - t, alpha); ov_block(cb, sp, x1 - t, y0 + t, x1, y1 - t, alpha);
}
static void ov_render(VkCommandBuffer cb, int mode, int menu, int fps) {
    float W = (float)g_sext.width, H = (float)g_sext.height, op = dm_overlay_opacity();
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t now = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
    int edit = menu >= 0 && !(menu >> 16 & 1) && (menu & OVE_ST);   // the layout editor: the gamepad over the held frame, every control (shown or not)
    if (edit) mode = 1;
    float bx = g_ov.sp[SP_BLACK][0], by = g_ov.sp[SP_BLACK][1];
    if (menu >= 0 && !edit) {   // paused: dim the frame and draw only the modal panel
        ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.55f);
        float r[4]; ov_menu_rect(W, H, r);
        ov_rect(cb, r[0], r[1], r[0] + r[2], r[1] + r[3], 0, (float)(g_ov.h + g_ov.sh), (float)g_ov.pw, (float)(g_ov.h + g_ov.sh + g_ov.ph), 1);
    } else if (edit) {
        ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.30f);
        if (menu & OVE_GRID_ON) {
            float step = H / OVE_GRID_ROWS, t = fmaxf(1, H * 0.001f);
            for (int i = 1; i * step < W; i++) { float x = i * step; ov_block(cb, SP_WHITE, x - t / 2, 0, x + t / 2, H, 0.20f); }
            for (int i = 1; i < OVE_GRID_ROWS; i++) { float y = i * step; ov_block(cb, SP_WHITE, 0, y - t / 2, W, y + t / 2, 0.20f); }
        }
    }
    const ov_theme *th = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; int tbound = 0;   // (the theme's texture bound)
    if ((menu < 0 || edit) && mode == 1 && th) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL); tbound = 1;
        ov_theme_draw(cb, th, op);
    } else if ((menu < 0 || edit) && mode == 1) {   // without a theme: the outlines (their opacity: 60% looks as they always did), the knobs and the glows
        float fo = fminf(1, op / 0.6f);
        ov_rect(cb, 0, 0, W, H, 0, 0, (float)g_ov.w, (float)g_ov.h, fo);
        for (int i = 0; i < OV_N; i++) { const ov_ctl *c = &OV_CTLS[i]; float b[4]; ov_box(c, W, H, b); if (ov_off(c)) continue;
            if (c->kind == OV_STICK_L || c->kind == OV_STICK_R) {
                float dx, dy; dm_overlay_knob(c->kind == OV_STICK_R, &dx, &dy); float travel = b[2] * (1 - OV_KNOB);   // the knob's edge reaches the ring
                ov_sprite(cb, i, b[0] + dx * travel, b[1] + dy * travel, b[2] * OV_KNOB, fo);
            } else if (c->kind == OV_BUTTON) { float g = ov_glow(dm_overlay_pressed(i, 0), now); if (g <= 0) continue;
                if (!ov_round(c)) ov_sprite(cb, i, b[0], b[1], b[2], g); else ov_sprite(cb, SP_DISC, b[0], b[1], b[2] * 0.93f, g); }
            else if (c->kind == OV_DPAD) for (int k = 0; k < 4; k++) {
                float g = ov_glow(dm_overlay_pressed(i, OV_DPAD_BITS[k]), now), ox, oy, dr; if (g <= 0) continue;
                ov_dpad_dir(k, &ox, &oy, &dr); ov_sprite(cb, SP_DISC, b[0] + ox * b[2], b[1] + oy * b[2], dr * b[2] * 0.93f, g);
            }
        }
    }
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU && mode && (menu < 0 || edit) && dm_overlay_menu_visible()) {
        float ma = mode == 1 && (menu < 0 || edit) ? fmaxf(op, 0.5f) : OV_MENU_ALPHA;   // (findable at any opacity)
        if (th) { if (!tbound) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL); tbound = 1; }
                  ov_theme_menu(cb, th, i, ma); continue; }
        const ov_ctl *c = &OV_CTLS[i]; float b[4], g = ov_glow(dm_overlay_pressed(i, 0), now); ov_box(c, W, H, b);
        ov_sprite(cb, i, b[0], b[1], b[2], ma);
        if (g > 0) ov_sprite(cb, i, b[0], b[1], b[2], g);
    }
    if (tbound) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);   // the rest is the procedural texture's
    if (edit) {   // every control's box faintly, the chosen one in the accent colour; the toolbar; the prompt over a darker frame
        int sel = (menu >> 8 & 255) - 1; float t = fmaxf(2, H * 0.003f);
        for (int i = 0; i < OV_N; i++) { float b[4]; ov_box(&OV_CTLS[i], W, H, b);
            if (dm_overlay_hidden(dm_overlay_layout(), i)) ov_block(cb, SP_BLACK, b[0] - b[2], b[1] - b[3], b[0] + b[2], b[1] + b[3], 0.60f);   // hidden in play: darkened here
            if (i == sel) ov_frame(cb, SP_ACCENT, b, 2 * t, 1); else ov_frame(cb, SP_WHITE, b, t, 0.35f); }
        float tb[4], pr[4], a[4], p[4], y0 = (float)(g_ov.h + g_ov.sh); ov_ed_rects(tb, pr); ov_ed_rect(W, H, a); ov_ed_prompt_rect(W, H, p);
        ov_rect(cb, a[0], a[1], a[0] + a[2], a[1] + a[3], tb[0], y0 + tb[1], tb[0] + tb[2], y0 + tb[1] + tb[3], 1);
        if (menu & 1) {
            ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.45f);
            ov_rect(cb, p[0], p[1], p[0] + p[2], p[1] + p[3], pr[0], y0 + pr[1], pr[0] + pr[2], y0 + pr[1] + pr[3], 1);
        }
    }
    if (fps && menu < 0) ov_fps(cb, now);
}
// the theme's atlas for a layout into its texture, once (overlay_theme.c reads it at the first present that shows the gamepad in that layout): copied in this
// present's command buffer; its staging buffer goes at a later present, once the copy has run (its slot's fence signalled, or the slot came round again)
typedef struct {
    VkImage img; VkDeviceMemory mem; VkImageView view;
    VkBuffer up; VkDeviceMemory upm; void *px;
} ov_atlas_resources;
static void ov_atlas_drop(ov_atlas_resources *a) {
    if(a->px)vkUnmapMemory(V.dev,a->upm);
    if(a->up)vkDestroyBuffer(V.dev,a->up,NULL);
    if(a->upm)vkFreeMemory(V.dev,a->upm,NULL);
    if(a->view)vkDestroyImageView(V.dev,a->view,NULL);
    if(a->img)vkDestroyImage(V.dev,a->img,NULL);
    if(a->mem)vkFreeMemory(V.dev,a->mem,NULL);
    *a=(ov_atlas_resources){0};
}
// Allocate all resources before publishing any handle to the overlay.
// On failure no GPU command refers to these temporary resources.
static int ov_atlas_make(uint32_t w,uint32_t h,ov_atlas_resources *out) {
    ov_atlas_resources a={0};
    if(!w||!h||(uint64_t)w*h>SIZE_MAX/4)return 0;
    VkImageCreateInfo ic={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,NULL,0,VK_IMAGE_TYPE_2D,VK_FORMAT_R8G8B8A8_UNORM,{w,h,1},1,1,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,VK_SHARING_MODE_EXCLUSIVE,0,NULL,VK_IMAGE_LAYOUT_UNDEFINED};
    if(vkCreateImage(V.dev,&ic,NULL,&a.img)!=VK_SUCCESS){a.img=VK_NULL_HANDLE;goto fail;}
    VkMemoryRequirements req;vkGetImageMemoryRequirements(V.dev,a.img,&req);
    uint32_t mt=vk_mem_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,0);
    if(mt==UINT32_MAX)goto fail;
    VkMemoryAllocateInfo ai={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,req.size,mt};
    if(vkAllocateMemory(V.dev,&ai,NULL,&a.mem)!=VK_SUCCESS){a.mem=VK_NULL_HANDLE;goto fail;}
    if(vkBindImageMemory(V.dev,a.img,a.mem,0)!=VK_SUCCESS)goto fail;
    VkImageViewCreateInfo vi={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,NULL,0,a.img,VK_IMAGE_VIEW_TYPE_2D,VK_FORMAT_R8G8B8A8_UNORM,{0},{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    if(vkCreateImageView(V.dev,&vi,NULL,&a.view)!=VK_SUCCESS){a.view=VK_NULL_HANDLE;goto fail;}
    VkBufferCreateInfo bc={VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,NULL,0,(VkDeviceSize)w*h*4,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,VK_SHARING_MODE_EXCLUSIVE};
    if(vkCreateBuffer(V.dev,&bc,NULL,&a.up)!=VK_SUCCESS){a.up=VK_NULL_HANDLE;goto fail;}
    vkGetBufferMemoryRequirements(V.dev,a.up,&req);
    mt=vk_mem_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,0);
    if(mt==UINT32_MAX)goto fail;
    ai.allocationSize=req.size;ai.memoryTypeIndex=mt;
    if(vkAllocateMemory(V.dev,&ai,NULL,&a.upm)!=VK_SUCCESS){a.upm=VK_NULL_HANDLE;goto fail;}
    if(vkBindBufferMemory(V.dev,a.up,a.upm,0)!=VK_SUCCESS)goto fail;
    if(vkMapMemory(V.dev,a.upm,0,VK_WHOLE_SIZE,0,&a.px)!=VK_SUCCESS){a.px=NULL;goto fail;}
    *out=a;return 1;
fail:
    ov_atlas_drop(&a);return 0;
}
static void ov_theme_upload(VkCommandBuffer cb, uint32_t k, int lay) {
    typeof(g_tt[0]) *T = &g_tt[lay];
    if (T->up && (k == T->upk || vkWaitForFences(V.dev, 1, &g_pfence[T->upk], 1, 0) == VK_SUCCESS)) { vkDestroyBuffer(V.dev, T->up, NULL); vkFreeMemory(V.dev, T->upm, NULL); T->up = VK_NULL_HANDLE; }
    if (T->ready) return;
    const ov_theme *t = dm_overlay_theme(lay); T->ready = -1;
    if (!t || !t->px) return;
    ov_atlas_resources a={0};
    if(t->w<=0||t->h<=0||!ov_atlas_make((uint32_t)t->w,(uint32_t)t->h,&a)) {
        dm_overlay_theme_done(t);
        VKRED_ONCE(95,"overlay theme allocation failed: using procedural controls");return;
    }
    memcpy(a.px,t->px,(size_t)t->w*t->h*4);
    vkUnmapMemory(V.dev,a.upm);a.px=NULL;
    dm_overlay_theme_done(t);
    VkDescriptorSetAllocateInfo da={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,NULL,g_ov.pool,1,&g_ov.dsl};
    if(vkAllocateDescriptorSets(V.dev,&da,&T->set)!=VK_SUCCESS) {
        T->set=VK_NULL_HANDLE;ov_atlas_drop(&a);
        VKRED_ONCE(95,"overlay theme descriptor set failed: using procedural controls");return;
    }
    T->img=a.img;T->mem=a.mem;T->view=a.view;T->up=a.up;T->upm=a.upm;
    VkDescriptorImageInfo ii = {g_ov.samp, T->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, T->set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, T->img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy c = {0, (uint32_t)t->w, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)t->w, (uint32_t)t->h, 1}};
    vkCmdCopyBufferToImage(cb, T->up, T->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    T->t = t; T->upk = k; T->ready = 1;
}
// Optional overlay infrastructure is published only when fully initialized.
static int overlay_init(void) {
    if (g_ov.dsl) return 1;
    VkDescriptorSetLayout dsl=VK_NULL_HANDLE;
    VkPipelineLayout layout=VK_NULL_HANDLE;
    VkDescriptorPool pool=VK_NULL_HANDLE;
    VkDescriptorSet set=VK_NULL_HANDLE;
    VkSampler samp=VK_NULL_HANDLE;
    VkDescriptorSetLayoutBinding b={0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,NULL};
    VkDescriptorSetLayoutCreateInfo li={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,NULL,0,1,&b};
    if(vkCreateDescriptorSetLayout(V.dev,&li,NULL,&dsl)!=VK_SUCCESS) return 0;
    VkPushConstantRange pr={VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(ov_quad)};
    VkPipelineLayoutCreateInfo pl={VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,NULL,0,1,&dsl,1,&pr};
    if(vkCreatePipelineLayout(V.dev,&pl,NULL,&layout)!=VK_SUCCESS) goto drop_dsl;
    VkDescriptorPoolSize ps={VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,3};
    VkDescriptorPoolCreateInfo pi={VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,NULL,0,3,1,&ps};
    if(vkCreateDescriptorPool(V.dev,&pi,NULL,&pool)!=VK_SUCCESS) goto drop_layout;
    VkDescriptorSetAllocateInfo ai={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,NULL,pool,1,&dsl};
    if(vkAllocateDescriptorSets(V.dev,&ai,&set)!=VK_SUCCESS) goto drop_pool;
    VkSamplerCreateInfo si={VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,NULL,0,VK_FILTER_LINEAR,VK_FILTER_LINEAR,VK_SAMPLER_MIPMAP_MODE_NEAREST,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if(vkCreateSampler(V.dev,&si,NULL,&samp)!=VK_SUCCESS) goto drop_pool;
    g_ov.dsl=dsl;g_ov.layout=layout;g_ov.pool=pool;g_ov.set=set;g_ov.samp=samp;
    return 1;
drop_pool:
    vkDestroyDescriptorPool(V.dev,pool,NULL);
drop_layout:
    vkDestroyPipelineLayout(V.dev,layout,NULL);
drop_dsl:
    vkDestroyDescriptorSetLayout(V.dev,dsl,NULL);
    VKRED_ONCE(95,"overlay initialization failed; omitting optional overlay");
    return 0;
}
static int overlay_shader_modules(VkShaderModule *vm,VkShaderModule *fm) {
    *vm=*fm=VK_NULL_HANDLE;
    VkShaderModule v=VK_NULL_HANDLE,f=VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vc={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,NULL,0,sizeof overlay_vert_spv,overlay_vert_spv};
    if(vkCreateShaderModule(V.dev,&vc,NULL,&v)!=VK_SUCCESS) return 0;
    VkShaderModuleCreateInfo fc={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,NULL,0,sizeof overlay_frag_spv,overlay_frag_spv};
    if(vkCreateShaderModule(V.dev,&fc,NULL,&f)!=VK_SUCCESS) {
        vkDestroyShaderModule(V.dev,v,NULL);return 0;
    }
    *vm=v;*fm=f;return 1;
}
static int overlay_ready(VkCommandBuffer cb, uint32_t k, int menu,int redraw) {
    uint32_t w = g_sext.width / 2, h = g_sext.height / 2; int lay = dm_overlay_layout();
    if (!w || !h || (unsigned)lay>=sizeof g_tt/sizeof g_tt[0]) return 0;
    if (!overlay_init()) return 0;
    if (!g_ov.pipe || g_ov.pfmt != g_sfmt) {   // the pipeline renders into the swapchain's format (the last format's goes: swap_destroy waited for the device on every path that changes g_sfmt)
        if (g_ov.pipe) { vkDestroyPipeline(V.dev, g_ov.pipe, NULL); g_ov.pipe = VK_NULL_HANDLE; }
        VkShaderModule vm, fm;
        if (!overlay_shader_modules(&vm,&fm)) return 0;
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL},
                                                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {1, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, 0xf};
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &g_sfmt};
        if (!V.has_dynrender && g_ov.rp) { ov_fb_drop(); vkDestroyRenderPass(V.dev, g_ov.rp, NULL); g_ov.rp = VK_NULL_HANDLE; }   // the pass follows the swapchain's format, as the pipeline does
        VkRenderPass orp = V.has_dynrender ? VK_NULL_HANDLE : ov_rp();
        if (!V.has_dynrender && !orp) { vkDestroyShaderModule(V.dev, vm, NULL); vkDestroyShaderModule(V.dev, fm, NULL); return 0; }
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, orp ? NULL : &rci, 0, 2, ss, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &cbs, &dy, g_ov.layout, orp};
        VkPipeline pipe=VK_NULL_HANDLE;
        VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &pipe);
        vkDestroyShaderModule(V.dev, vm, NULL); vkDestroyShaderModule(V.dev, fm, NULL);
        if (r) {
            if(pipe) vkDestroyPipeline(V.dev,pipe,NULL);
            VKRED_ONCE(92, "overlay pipeline failed: %d", r); return 0;
        }
        g_ov.pipe=pipe;g_ov.pfmt = g_sfmt;
        vk_pipeline_cache_changed();
    }
    ov_theme_upload(cb, k, lay);
    if (!g_ov.view || g_ov.w != w || g_ov.h != h || g_ov.lay != lay || (g_tt[lay].ready != 1 && g_ov.cver != dm_overlay_custom_ver())) {   // (re)rasterize for this window size and layout
        // No wait for a first allocation, and no global idle for resize.
        // The atlas descriptor and image can change only after their last
        // consumer retires. Live frames defer an unsafe replacement.
        if (!overlay_atlas_ready(redraw)) return 0;
        g_ov.cver = dm_overlay_custom_ver();   // (and, without a theme, the player's own layout: the outlines are in the static layer)
        if (g_ov.view) { vkDestroyImageView(V.dev, g_ov.view, NULL); vkDestroyImage(V.dev, g_ov.img, NULL); vkFreeMemory(V.dev, g_ov.mem, NULL); vkUnmapMemory(V.dev,g_ov.upm); vkDestroyBuffer(V.dev, g_ov.up, NULL); vkFreeMemory(V.dev, g_ov.upm, NULL); }
        // Release the retired backing before allocating its replacement to
        // avoid doubling atlas memory at resize. A failed replacement retries
        // from an explicitly empty state, never from stale handles.
        g_ov.view=VK_NULL_HANDLE;g_ov.img=VK_NULL_HANDLE;g_ov.mem=VK_NULL_HANDLE;
        g_ov.up=VK_NULL_HANDLE;g_ov.upm=VK_NULL_HANDLE;g_ov.px=NULL;g_ov.uploaded=0;
        g_ov.lay = lay; uint32_t sh = ov_layout_sprites(w, h); float mr[4]; ov_menu_rect((float)g_sext.width, (float)g_sext.height, mr);
        g_ov.pw = (uint32_t)(mr[2] / 2) + 1; g_ov.ph = (uint32_t)(mr[3] / 2) + 1; if (g_ov.pw > w) g_ov.pw = w;
        g_ov.gs = (uint32_t)fmaxf(2, roundf(h * 0.022f / PF_CAP)); // counter glyphs, 2.2% of window height
        // Wrap narrow DeX windows instead of clipping the final glyphs.
        while (g_ov.gs > 1 && strlen(OV_FPS_ATLAS) * ov_fps_cell() > w) g_ov.gs--;
        unsigned cols = ov_fps_cols(w);
        g_ov.gh = ov_fps_height() * ((strlen(OV_FPS_ATLAS) + cols - 1) / cols);
        uint32_t th = h + sh + g_ov.ph + g_ov.gh;
        ov_atlas_resources a={0};
        if(!ov_atlas_make(w,th,&a)) {
            VKLOG("[RED] procedural overlay atlas allocation failed; omitting overlay");
            return 0;
        }
        g_ov.img=a.img;g_ov.mem=a.mem;g_ov.view=a.view;
        g_ov.up=a.up;g_ov.upm=a.upm;g_ov.px=a.px;
        g_ov.w = w; g_ov.h = h; g_ov.sh = sh; ov_raster(g_ov.px, w, h, sh);
        memset(g_ov.px + (size_t)w * (h + sh) * 4, 0, (size_t)w * (g_ov.ph + g_ov.gh) * 4);
        ov_fps_glyphs(); // Previously never called: FPS numbers rendered from an empty atlas.
        VkDescriptorImageInfo ii = {g_ov.samp, g_ov.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_ov.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
        vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
        g_ov.uploaded = 0; g_ov.panel = -1;
    }
    int scroll=dm_menu_scroll_units();
    int panel_changed=menu!=g_ov.panel||scroll!=g_ov.panel_scroll;
    uint32_t y0 = 0, rows = g_ov.h + g_ov.sh + g_ov.ph + g_ov.gh;   // the rows to upload
    if (g_ov.uploaded && menu >= 0 && panel_changed) {   // only the panel, after the last copy out of the buffer has run
        // Other slots only sample the atlas image, not its CPU staging
        // buffer. The existing image barriers order those GPU accesses.
        // A failed retirement must not permit a host write into live data.
        if (!overlay_upload_ready(redraw)) return 0;
        y0 = g_ov.h + g_ov.sh; rows = g_ov.ph; g_ov.uploaded = 0;
    }
    if (menu >= 0 && panel_changed) { ov_panel(menu,scroll); g_ov.panel = menu; g_ov.panel_scroll=scroll; }
    if (!g_ov.uploaded) {
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, y0 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, g_ov.img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkBufferImageCopy c = {(VkDeviceSize)y0 * g_ov.w * 4, g_ov.w, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)y0, 0}, {g_ov.w, rows, 1}};
        vkCmdCopyBufferToImage(cb, g_ov.up, g_ov.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        g_ov.uploaded = 1; g_overlay_upload_slot=(int)k;
        g_overlay_use_slot=(int)k;
    }
    return 1;
}
// ---- frame pacing on the display (VK_GOOGLE_display_timing) ----
// Without a time of its own a frame goes on screen at the first vsync after it is latched. Mario vs. Donkey Kong at 60 fps on the Legion Y700's 120 Hz panel was ready about
// 4.6 ms before that latch (SurfaceFlinger's latency: 12.9 ms from ready to shown, GPU 9.5-10.5 ms a frame), and about one frame in ten missed it by a millisecond or so: shown
// for three vsyncs, the next one for one (11 of 125 frames each way, a visible stutter; Hades II's title, ready far earlier, showed every frame for two). Each frame now gets a
// desired present time: the last one's plus the game's period, on the display's vsync grid (anchored at a past frame's actual present time), half a vsync before that vsync so
// it cannot go out early. A frame that would not be ready in time moves the cadence to the first vsync it can make (a "resync": one longer frame, and from then on a vsync of
// slack). The pause menu's redraws carry no time. DM_VK_PACE=0 (live) presents without times
static _Atomic uint64_t g_refresh_published;
static uint64_t g_refresh_ns, g_pace_target, g_pace_ideal, g_pace_anchor, g_pace_n, g_pace_resync, g_pace_slip;
static uint32_t g_pace_anchor_first, g_pace_anchor_id;
// Only real-source deadline misses may add reconstruction pressure.
static uint64_t g_pace_real_slip;
static uint64_t g_pace_horizon, g_pace_ready;
static vk_native_fifo_guard g_native_fifo;
static uint64_t g_committed_last_present_ns;
static uint64_t g_native_fifo_outputs;
// Present-owner one-shot; cleared only after accepted real output or lifecycle reset.
static int g_pace_source_recovery;
static VkFence g_pace_last_fence; static int g_pace_on = 1;
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
// ---- the frame generation's state, for the paths outside the present thread ----
// The output stream's period (ns; 0 = the frame generation is off): the rate the window asks the system for, so the panel can carry the extra images. Without it the
// panel stays at the game's own rate and the extra presents do not fit into its refreshes, which slows the game down (the FIFO swapchain carries one image a refresh)
// The images presented per game frame (1 = the game alone): the adaptive frame rate judges the game's own wait for the present thread by it (with the frame
// generation on that wait is longer by design, not a slow frame)
static _Atomic uint64_t g_fg_out_ns; static _Atomic int g_fg_images = 1; static _Atomic int g_refresh_voted;
int vk_fg_images(void) { return atomic_load(&g_fg_images); }
// The rate the window asks the system for: the game's own, or the frame generation's output rate while it is on (the panel has to carry the extra images: with the
// game's own rate the panel stays at 60 Hz, where two images do not fit into one refresh — the FIFO swapchain carries one a refresh — and the present thread then runs
// at half the game's rate with the game waiting behind it)
static double window_fps(double period, int configured_fps) {
    uint64_t out_ns = atomic_load(&g_fg_out_ns);
    if (out_ns) return 1e9 / (double)out_ns;
    // A 60 Hz vote from a game's preferred cadence can choose a display
    // mode that cannot show evenly spaced 25 ms frames. Vote for the user's
    // pinned 40 fps so Android can choose a compatible multiple.
    if (configured_fps == 40) return 40.0;
    return period > 0 ? 1.0 / period : 60.0;
}
// Whether the window's rate has to be asked for again: a higher rate at once, a lower one only after the current one held for 60 presents (a panel that changes its
// mode for every vote flickers, and the game that switches its own present interval would send it back and forth)
static int window_rate_changed(double fps, double *rate_fps, double *want_fps, uint64_t *want_since, uint64_t presents) {
    // Ignore numerical jitter of a few hundredths of a Hz, but retain
    // distinct rates (including 59.94 versus 60) and the lower-rate hold.
    const double tolerance=0.05;
    if (!(fps>0) || !isfinite(fps)) return 0;
    if (*want_fps==0 || fabs(fps-*want_fps)>tolerance) { *want_fps = fps; *want_since = presents; }
    if (*rate_fps>0 && fabs(fps-*rate_fps)<=tolerance) return 0;
    if (fps > *rate_fps) { *rate_fps = fps; return 1; }
    if (presents - *want_since >= 60) { *rate_fps = fps; return 1; }
    return 0;
}
// ---- the performance HUD's counters (dm_present_sample) ----
// The game's frames presented, the frame generation's frames presented, and the intervals between the game's frames (their sum and their count)
// for the average frame time. The app reads two samples a second apart and does the arithmetic.
static _Atomic uint64_t g_hud_game, g_hud_gen, g_hud_span_ns, g_hud_span_n;
static _Atomic uint64_t g_hud_last_ns;   // the last game's frame's present time (the present thread's own clock)
static void hud_count(int with_meta, double period, uint64_t now) {
    if (period < 0) return;   // Paused redraws are neither real nor generated frames.
    if (!with_meta) {
        atomic_fetch_add_explicit(&g_hud_gen, 1, memory_order_relaxed);
        return;
    }
    atomic_fetch_add_explicit(&g_hud_game, 1, memory_order_relaxed);
    uint64_t last = atomic_load_explicit(&g_hud_last_ns, memory_order_relaxed);
    atomic_store_explicit(&g_hud_last_ns, now, memory_order_relaxed);
    if (last && now > last && now - last < 2000000000ull) {
        atomic_fetch_add_explicit(&g_hud_span_ns, now - last, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_hud_span_n, 1, memory_order_relaxed);
    }
}
uint64_t vk_refresh_cycle_ns(void);
void dm_present_sample(uint64_t out[5]) {
    if (!out) return;
    out[0] = atomic_load_explicit(&g_hud_game, memory_order_relaxed);
    out[1] = atomic_load_explicit(&g_hud_gen, memory_order_relaxed);
    out[2] = atomic_load_explicit(&g_hud_span_ns, memory_order_relaxed);
    out[3] = atomic_load_explicit(&g_hud_span_n, memory_order_relaxed);
    out[4] = vk_refresh_cycle_ns();
}
static uint64_t g_refresh_query_at, g_feedback_query_at, g_pace_poll_n;
static uint64_t g_refresh_next_source, g_refresh_fast_until;
static void pace_reset(void) {
    g_committed_last_present_ns=0;
    memset(&g_native_fifo, 0, sizeof g_native_fifo);
    g_pace_target = g_pace_ideal = g_pace_anchor = g_refresh_ns = 0;
    // Rebuilding the swapchain changes the source counter, not the vote's age.
    g_refresh_fast_until = g_refresh_fast_until > g_pace_poll_n ?
        g_refresh_fast_until - g_pace_poll_n : 0;
    // Driver cooldowns are monotonic deadlines, not swapchain feedback.
    // Recreating WSI must not immediately repeat a slow timing query.
    g_pace_poll_n = 0;
    g_refresh_next_source = 0;
    g_pace_anchor_first = g_pace_id + 1;
    g_pace_last_fence = VK_NULL_HANDLE;
    g_pace_source_recovery = 0;
    atomic_store(&g_refresh_published, 0);
}
static uint64_t pace_query_next(const char *query, uint64_t source, uint64_t start,
                                uint64_t end, VkResult result) {
    uint64_t elapsed = end - start;
    uint64_t delay = vk_pace_timing_query_delay(elapsed, g_refresh_ns, result >= 0);
    if (delay && vk_pass_dump_user_active())
        VKLOG("[perf] DISPLAY_TIMING_QUERY source=%llu query=%s elapsed_ns=%llu retry_ns=%llu result=%d",
              (unsigned long long)source, query, (unsigned long long)elapsed,
              (unsigned long long)delay, result);
    uint64_t deadline = end + delay;
    vk_pace_timing_query_couple(elapsed, g_refresh_ns, deadline,
                               &g_refresh_query_at, &g_feedback_query_at);
    return deadline;
}
static uint64_t pace_snap(uint64_t t) {   // the first vsync at or after t on the grid through the anchor
    return vk_pace_snap(t,g_refresh_ns,g_pace_anchor);
}
// Poll once per real source. Neither ANativeWindow_setFrameRate nor Android
// hasArrSupport is an active VRR signal. EXT describes this particular swapchain,
// including a compositor changing its timing when a DeX window is resized.
static int display_poll(uint64_t source) {
    dm_display_info info = dm_front_display_info();
    int changed = info.generation != g_display.info.generation;
    int preference = dm_menu_display_pacing();
    if (changed) {
        // Even two 60 Hz displays have distinct phases and presentation history.
        present_time_reset();
        g_display.info = info;
        g_refresh_next_source = 0;
    }
    changed |= g_display.preference != preference;
    g_display.preference = preference;
    int previous = g_display.timing;
    if (V.get_swapchain_timing) {
        uint64_t start = mono_ns();
        if (start >= g_display.next_query && start >= g_refresh_query_at) {
            VkSwapchainTimingPropertiesEXT props = {.sType=VK_STRUCTURE_TYPE_SWAPCHAIN_TIMING_PROPERTIES_EXT};
            VkResult r = V.get_swapchain_timing(V.dev, g_swap, &props, NULL);
            uint64_t end = mono_ns();
            g_refresh_query_at = pace_query_next("mode", source, start, end, r);
            dm_display_observe(&g_display, end, r==VK_SUCCESS ? props.refreshDuration : 0,
                r==VK_SUCCESS ? props.refreshInterval : 0, r==VK_NOT_READY || (r==VK_SUCCESS && !props.refreshDuration));
        } else if (start >= g_display.expires) {
            g_display.timing = DM_REFRESH_UNKNOWN;
            g_display.ext_ns = 0;
        }
    }
    int flexible = g_pace_on && dm_display_use_flexible(&g_display);
    changed |= previous != g_display.timing || flexible != g_display.flexible;
    g_display.flexible = flexible;
    return changed;
}
// Only the present owner calls this, during synchronous LSFG admission.
int vk_flexible_pacing(void) { return g_display.flexible; }

// Swapchain host access is serialized by g_present_mu. These device
// queries do not access VkQueue; keep them outside the replay submit lock.
static void pace_poll(uint64_t source) {
    if (!g_swap) return;
    uint64_t poll_n = g_pace_poll_n++;
    if (poll_n % 30 == 0) { const char *e = getenv("DM_VK_PACE"); g_pace_on = !(e && !atoi(e)); }
    // A vote starts a 300-source window, not a budget of 300 queries.
    // Schedule from admitted sources and leave the driver cooldown intact.
    if (atomic_load_explicit(&g_refresh_voted, memory_order_relaxed) &&
        atomic_exchange_explicit(&g_refresh_voted, 0, memory_order_relaxed)) {
        g_refresh_fast_until = poll_n + 300;
        if (g_refresh_next_source > poll_n + 3) g_refresh_next_source = poll_n + 3;
    }
    int changed = display_poll(source);
    if (V.has_dtiming && (!g_refresh_ns || poll_n >= g_refresh_next_source)) {
        uint64_t start = mono_ns();
        if (start >= g_refresh_query_at) {
            g_refresh_next_source = poll_n + (poll_n < g_refresh_fast_until ? 30 : 120);
            VkRefreshCycleDurationGOOGLE rc;
            VkResult result = vkGetRefreshCycleDurationGOOGLE(V.dev, g_swap, &rc);
            g_refresh_query_at = pace_query_next("refresh", source, start, mono_ns(), result);
            if (result == VK_SUCCESS)
                vk_pace_refresh_update(&g_display.google_ns, rc.refreshDuration);
        }
    }
    uint64_t refresh = dm_display_refresh(&g_display);
    if (changed || refresh != g_refresh_ns) {
        g_refresh_ns = refresh;
        atomic_store(&g_refresh_published, refresh);
        g_committed_last_present_ns = 0;
        g_pace_target = g_pace_ideal = g_pace_anchor = 0;
        g_pace_anchor_first = g_pace_id + 1;
        vk_native_fifo_refresh_epoch(&g_native_fifo, g_pace_anchor_first);
        VKLOG("[perf] DISPLAY_MODE display=%d mode=%d mode_hz=%.3f arr=%d google_hz=%.3f ext=%d timing=%s pacing=%s flexible=%d refresh_ns=%llu",
              g_display.info.valid ? g_display.info.display_id : -1, g_display.info.mode_id,
              g_display.info.refresh_ns ? 1e9/g_display.info.refresh_ns : 0., g_display.info.arr,
              g_display.google_ns ? 1e9/g_display.google_ns : 0., !!V.get_swapchain_timing,
              dm_display_status(&g_display), dm_pacing_name(g_display.preference),
              g_display.flexible, (unsigned long long)refresh);
    }
    if (!V.has_dtiming) return;
    uint64_t start = mono_ns();
    if (start < g_feedback_query_at) return;
    VkPastPresentationTimingGOOGLE pt[DM_DISPLAY_FEEDBACK_BATCH]; uint32_t np = DM_DISPLAY_FEEDBACK_BATCH;
    VkResult result = vkGetPastPresentationTimingGOOGLE(V.dev, g_swap, &np, pt);
    uint64_t feedback_now = mono_ns();
    g_feedback_query_at = pace_query_next("history", source, start, feedback_now, result);
    if (result >= 0) {
        for (uint32_t i = 0; i < np; i++) {
            if (!vk_pace_feedback_time_valid(pt[i].actualPresentTime,feedback_now)) {
                ++g_pres_ids.invalid; continue;
            }
            const dm_display_output *out=present_time_record(pt[i].presentID,pt[i].actualPresentTime);
            if(!out)continue; // duplicate or expired mapping cannot advance the grid
            if (vk_pace_anchor_update(&g_pace_anchor,g_pace_anchor_first,
                pt[i].presentID,pt[i].actualPresentTime,feedback_now))
                g_pace_anchor_id=pt[i].presentID;
            if (out->source && out->desired_ns == pt[i].desiredPresentTime &&
                vk_native_fifo_feedback(&g_native_fifo, pt[i].presentID, pt[i].desiredPresentTime,
                    pt[i].earliestPresentTime, pt[i].actualPresentTime, pt[i].presentMargin, g_refresh_ns)) {
                g_pace_target = g_pace_ideal = 0;
                VKLOG("[perf] NATIVE_FIFO_RECOVERY source=%llu id=%u refresh_ns=%llu margin_ns=%llu",
                      (unsigned long long)out->source, pt[i].presentID,
                      (unsigned long long)g_refresh_ns, (unsigned long long)pt[i].presentMargin);
            }
#ifdef __ANDROID__
            crash_trace_present(DM_TRACE_DISPLAY, pt[i].actualPresentTime,
                                out->source, out->id, out->ticket != 0);
#endif
            if (out->source && g_refresh_ns && out->desired_ns &&
                out->desired_ns == pt[i].desiredPresentTime &&
                (uint32_t)(pt[i].presentID - g_pace_anchor_first) < UINT32_C(0x80000000) &&
                pt[i].actualPresentTime > out->desired_ns &&
                pt[i].actualPresentTime - out->desired_ns > g_refresh_ns) {
                ++g_pace_slip;
                if (out->ticket) ++g_pace_real_slip;
            }
            if(vk_pass_dump_user_active()&&out->source)
                VKLOG("[perf] DISPLAY_FEEDBACK source=%llu id=%u kind=%s accepted_ns=%llu requested_ns=%llu desired_ns=%llu actual_ns=%llu earliest_ns=%llu margin_ns=%llu margin_in_recovery_bound=%d",
                    (unsigned long long)out->source,out->id,out->ticket?"real":"generated",
                    (unsigned long long)out->accepted_ns,(unsigned long long)out->desired_ns,
                    (unsigned long long)pt[i].desiredPresentTime,(unsigned long long)pt[i].actualPresentTime,
                    (unsigned long long)pt[i].earliestPresentTime,(unsigned long long)pt[i].presentMargin,
                    pt[i].presentMargin <= UINT64_C(1000000000));
        }
    }
}
// Compute the deadline after queue submission, using the polled display grid.
static uint64_t pace_desired(double period, uint64_t remaining_ns, uint64_t compose_ns,
                             vk_pace_decision *decision) {
    static vk_pace_pull pull;
    *decision = (vk_pace_decision){0};
    if (!V.has_dtiming || !g_swap) return 0;
    g_pace_n++;
    if (g_pace_n % 600 == 0 && vk_pass_dump_user_active()) VKLOG("[perf] display timing: %llu frames, %llu resyncs, %llu shown a vsync or more after their time (cumulative)%s",
                                   (unsigned long long)g_pace_n, (unsigned long long)g_pace_resync, (unsigned long long)g_pace_slip, g_pace_on ? "" : "; off (DM_VK_PACE=0)");
    if (g_pace_n % 600 == 0 && vk_pass_dump_user_active()) VKLOG("[perf] display dependency pacing: %llu retired dependency estimates, %llu horizon rebases (cumulative)",
        (unsigned long long)g_pace_ready, (unsigned long long)g_pace_horizon);
    if (!g_pace_on || !g_refresh_ns || !g_pace_anchor || !isfinite(period) || period <= 0 || period > 1.0) { g_pace_target = g_pace_ideal = 0; return 0; }
    // A stale grid must not reserve future WSI slots. Keep the last mapped
    // actual time for monotonic feedback admission, but discard its phase.
    uint64_t now=mono_ns();
    if (!vk_pace_anchor_fresh(g_pace_anchor,now,g_pace_anchor_id,g_pace_id,
                              (uint64_t)(period*1e9))) {
        g_pace_target=g_pace_ideal=0;
        return 0;
    }
    // The earliest vsync this frame can make: its GPU work (submitted just before), the blit, then the latch a vsync before it is shown. When the cadence's next vsync is
    // earlier, the cadence restarts half a vsync further out than that, so the next frames have room for the jitter: restarting at the earliest itself made 31 long frames
    // in 4,200 (5 shown late), and going on until the target was under a vsync away made 54 in 3,600 go out late
    uint64_t gpu = remaining_ns + compose_ns;
    if (!remaining_ns) g_pace_ready++;
    // The cadence advances unsnapped (g_pace_ideal) and only the frame's vsync is snapped: snapping each target and adding the period to it lost the fraction,
    // so a period that is not a whole number of vsyncs always rounded up (40 fps on a 60 Hz panel: 25 ms came out as 2 vsyncs every frame, 30 fps, on a Retroid Pocket 5)
    uint64_t t = 0;
    if (g_pace_target) {
        g_pace_ideal += (uint64_t)(period * 1e9);
        t = vk_pace_next_grid(g_pace_ideal,g_pace_target,g_refresh_ns,g_pace_anchor);
    }
    decision->grid_ns = t;
    decision->earliest_ns = now + gpu + g_refresh_ns;
    decision->action = VK_PACE_GRID;
    // Dependency and composition times are estimates. At full refresh a
    // tiny prediction error otherwise books an entire extra refresh even
    // when the image is already on the queue. Retain at least 3/4 refresh
    // of latch allowance. FIFO and the render semaphore still gate display.
    uint64_t tolerance = fabs(period*1e9 - (double)g_refresh_ns) < g_refresh_ns*.01 ?
        g_refresh_ns/4 : 0;
    if (t < decision->earliest_ns && decision->earliest_ns-t > tolerance) {
        decision->action = g_pace_target ? VK_PACE_DEADLINE_REBASE : VK_PACE_INITIAL;
        if (g_pace_target) g_pace_resync++;
        t = pace_snap(now + gpu + g_refresh_ns * 3 / 2);
        g_pace_ideal = t;
    }
    // Do not add another far-future explicit deadline to a backed-up FIFO.
    // Zero asks WSI for its earliest legal presentation, not a dropped frame.
    if (t > now + gpu + 3*g_refresh_ns + (uint64_t)(period*1e9)) {
        decision->action = VK_PACE_HORIZON_REBASE;
        g_pace_horizon++;
        g_pace_target = g_pace_ideal = 0;
        return 0;
    }
    t = vk_pace_pull_in(&pull, g_pace_target, t, decision->earliest_ns,
        (uint64_t)(period*1e9), g_refresh_ns, g_pace_slip,
        decision->action != VK_PACE_GRID, &g_pace_ideal);
    g_pace_target = t;
    return t - g_refresh_ns / 2;
}
// One presented image: the source (a game frame's window texture, or one of the frame generation's images),
// its picture rect inside the source, fitted into the swapchain, with the overlay drawn on top — the gamepad
// and the menus travel on EVERY presented image, the frame generation's included, or they would flicker at
// the game's own rate. with_meta: the game frame's extras (the sRGB pick on the first
// present, the picture-rect report for the touch mapping); a generated frame follows what it chose, and never
// flips (the chain was fed the texture already upright). period < 0: a redraw (ticket 0).
// Pick the scanout encoding from the source image on the actual present thread.
// Async presents call present_one directly (not present_window), so a shared
// metadata variable set only by present_window remained VK_FORMAT_UNDEFINED (0)
// on that path and forced an unnecessary, incorrectly formatted swapchain.
static VkFormat present_window_format(VkFormat src) {
    return src == VK_FORMAT_R8G8B8A8_SRGB || src == VK_FORMAT_B8G8R8A8_SRGB || src == VK_FORMAT_A8B8G8R8_SRGB_PACK32
        ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
}
static VkExtent2D picture_extent(int width, int height) {
    if (width <= 0 || height <= 0) return (VkExtent2D){0};
    uint32_t w, h;
    dm_recon_picture_extent((uint32_t)width, (uint32_t)height,
                            g_sext.width, g_sext.height, &w, &h);
    return (VkExtent2D){w, h};
}

// Identity copies preserve encoded pixels. A null vkimg_t is exclusively
// the LSFG-generated output at present_window's call site: out_new in
// dm_framegen.c allocates single-sample RGBA8 UNORM transfer sources.
static int present_exact_copy(const vkimg_t *im, VkImage src, int cw, int ch,
                              uint32_t dw, uint32_t dh, int flip_y) {
    return src && (im ? src == im->img && im->fmt == g_sfmt : g_sfmt == VK_FORMAT_R8G8B8A8_UNORM) &&
        !flip_y && cw > 0 && ch > 0 && (uint32_t)cw == dw && (uint32_t)ch == dh;
}
// These local fences cover the requested picture's reconstruction/FG
// chain and the prior output. An unrelated replay submission does not
// change a completed source dependency. This estimate cannot authorize
// resource reuse or substitute for any Vulkan synchronization.
static int present_dependency_ready(VkFence fence) {
    for (unsigned slot = 0; slot < sizeof g_pfence / sizeof g_pfence[0]; slot++) {
        if (g_pfence[slot] != fence) continue;
        unsigned bit = 1u << slot;
        if (g_present_fence_ready & bit) return 1;
        if (vkWaitForFences(V.dev, 1, &fence, VK_TRUE, 0) != VK_SUCCESS) return 0;
        g_present_fence_ready |= bit;
        return 1;
    }
    // A reconstruction or frame-generation fence is independently owned.
    return vkWaitForFences(V.dev, 1, &fence, VK_TRUE, 0) == VK_SUCCESS;
}
static int present_slot_ready(unsigned slot) {
    return g_swap && !g_present_failed && g_pfence[slot] && present_dependency_ready(g_pfence[slot]);
}
static uint64_t pace_dependencies_remaining(vk_replay_dependency dependency,
        VkFence source_chain, VkFence reused) {
    // The slot wait proved the old fence complete before its reset. After
    // submit this handle identifies new output work, not the old dependency.
    int chain_ready = source_chain && (source_chain == reused ||
        present_dependency_ready(source_chain));
    int previous_pending = g_pace_last_fence && g_pace_last_fence != source_chain &&
        g_pace_last_fence != reused &&
        !present_dependency_ready(g_pace_last_fence);
    return vk_pace_dependency_ns(g_refresh_ns, vk_gpu_execution_done(), dependency.last_serial,
        dependency.pending, dependency.submits, dependency.recent_ns,
        chain_ready, source_chain && !chain_ready, previous_pending);
}
// Separate capture-only windows for fence and acquire failures, by output kind.
static vk_present_reject_timing g_present_reject[2][2];
static void present_fence_rejected(uint64_t source, int real, uint64_t start, VkResult result) {
    if (source && vk_pass_dump_user_active())
        vk_present_reject_add(&g_present_reject[real?0:1][0],source,start,mono_ns(),result,1);
}
static void present_acquire_rejected(uint64_t source, int real, uint64_t start,
                                     unsigned attempts, VkResult result) {
    if (!source) return;
    int capture = vk_pass_dump_user_active();
    if (!real && !capture) return;
    uint64_t end = mono_ns();
    if (capture) vk_present_reject_add(&g_present_reject[real?0:1][1],source,start,end,result,attempts);
    VKLOG("[perf] PRESENT_ACQUIRE_REJECT source=%llu kind=%s attempts=%u elapsed_ns=%llu result=%d",
        (unsigned long long)source, real ? "real" : "generated", attempts,
        (unsigned long long)(end - start), result);
}
// Serialized by the presentation owner, including synchronous presentation.
static vk_present_cpu_timing g_present_cpu[2];
static void present_display_report(uint64_t ticket) {
    for (unsigned k=0;k<2;k++) {
        const dm_display_counts *c=&g_pres_ids.counts[k];
        VKLOG("[perf] DISPLAY_ACCOUNTING source=%llu kind=%s scope=process accepted=%llu displayed=%llu pending=%llu evicted=%llu reset=%llu untimed=%llu unknown_feedback=%llu duplicate_feedback=%llu invalid_feedback=%llu",
              (unsigned long long)ticket,k?"generated":"real",
              (unsigned long long)c->accepted,(unsigned long long)c->displayed,
              (unsigned long long)c->pending,(unsigned long long)c->evicted,
              (unsigned long long)c->reset,(unsigned long long)c->untimed,
              (unsigned long long)g_pres_ids.unknown,(unsigned long long)g_pres_ids.duplicate,
              (unsigned long long)g_pres_ids.invalid);
    }
}
static void present_cpu_report(void) {
    for(unsigned k=0;k<2;k++) {
        vk_present_cpu_timing w=vk_present_cpu_timing_take(&g_present_cpu[k]);
        if(!w.calls) continue;
        VKLOG("[perf] PRESENT_CPU_WINDOW first=%llu last=%llu kind=%s calls=%llu accepted=%llu "
              "fence_ns=%llu acquire_ns=%llu record_ns=%llu poll_ns=%llu lock_ns=%llu submit_ns=%llu pace_ns=%llu present_ns=%llu "
              "max_fence_ns=%llu max_acquire_ns=%llu max_record_ns=%llu max_poll_ns=%llu max_lock_ns=%llu max_submit_ns=%llu max_pace_ns=%llu max_present_ns=%llu",
              (unsigned long long)w.first,(unsigned long long)w.last,k?"generated":"real",
              (unsigned long long)w.calls,(unsigned long long)w.accepted,
              (unsigned long long)w.ns[0],(unsigned long long)w.ns[1],
              (unsigned long long)w.ns[2],(unsigned long long)w.ns[3],
              (unsigned long long)w.ns[4],(unsigned long long)w.ns[5],
              (unsigned long long)w.ns[6],(unsigned long long)w.ns[7],
              (unsigned long long)w.max_ns[0],(unsigned long long)w.max_ns[1],
              (unsigned long long)w.max_ns[2],(unsigned long long)w.max_ns[3],
              (unsigned long long)w.max_ns[4],(unsigned long long)w.max_ns[5],
              (unsigned long long)w.max_ns[6],(unsigned long long)w.max_ns[7]);
    }
    for (unsigned k=0;k<2;k++) for (unsigned stage=0;stage<2;stage++) {
        vk_present_reject_timing w=vk_present_reject_take(&g_present_reject[k][stage]);
        if (!w.calls) continue;
        VKLOG("[perf] PRESENT_REJECT_WINDOW first=%llu last=%llu kind=%s stage=%s calls=%llu attempts=%llu elapsed_ns=%llu max_ns=%llu last_result=%d",
              (unsigned long long)w.first,(unsigned long long)w.last,k?"generated":"real",stage?"acquire":"fence",
              (unsigned long long)w.calls,(unsigned long long)w.attempts,
              (unsigned long long)w.ns,(unsigned long long)w.max_ns,w.last_result);
    }
}
// A timeout leaves the semaphore unsignalled. Check teardown between
// bounded waits on that same slot, never after a successful acquisition.
// Immediate NOT_READY or early TIMEOUT still use the outer retry policy.
static VkResult present_acquire_slot(unsigned k,uint64_t budget,uint32_t *idx,unsigned *attempts) {
    const uint64_t slice=20000000ull;
    uint64_t start=budget?mono_ns():0,elapsed=0;
    for (;;) {
        if (window_retiring()) return VK_TIMEOUT;
        uint64_t left=budget-elapsed,wait=left<slice?left:slice;
        ++*attempts;
        VkResult result=vkAcquireNextImageKHR(V.dev,g_swap,wait,g_acq[k],VK_NULL_HANDLE,idx);
        if (result!=VK_TIMEOUT || left<=slice) return result;
        uint64_t spent=mono_ns()-start;
        if (spent>=budget || spent-elapsed<1000000ull) return result;
        elapsed=spent;
    }
}
static void present_source_submitted(uint64_t ticket);
static int present_one(vkimg_t *im, VkImage src, const int crop[4], VkExtent2D picture,
                        int flip_y, double period, uint64_t ticket, int with_meta,
                        uint64_t source_ticket,uint64_t optional_deadline_ns, const char **optional_reason, VkFence source_dependency) {
    int recovering = optional_deadline_ns==DM_PRESENT_RECOVERY_BATCH;
    int committed = optional_deadline_ns==DM_PRESENT_COMMITTED_BATCH || recovering;
    int optional = optional_reason != NULL && !committed;
    if (committed && optional_reason) *optional_reason="committed output failed";
    const char *native_fifo = V.driver_id == VK_DRIVER_ID_MESA_RADV ? getenv("DM_VK_NATIVE_FIFO_RECOVERY") : NULL;
    int radv_acquire = native_fifo && !strcmp(native_fifo,"1");
    static uint64_t radv_optional_backoff;
    if (optional) {
        if (radv_acquire && mono_ns() < radv_optional_backoff) {
            *optional_reason = "generated RADV acquire cooldown";
            return 0;
        }
        *optional_reason = "generated present rejected";
        if (!g_swap) {
            *optional_reason = "generated no swapchain before fence";
            return 0;
        }
        if (!dm_present_optional_wait(mono_ns(), optional_deadline_ns, period)) {
            *optional_reason = "generated deadline before fence";
            return 0;
        }
    }
    int cx = crop[0], cy = crop[1], cw = crop[2], ch = crop[3];
    uint32_t dw = picture.width, dh = picture.height;
    if (window_retiring() || g_present_failed || !dw || !dh || cw <= 0 || ch <= 0 || (!g_swap && !swap_make())) return 0;
    // A window resize between generated images can recreate the swapchain.
    if (dw > g_sext.width || dh > g_sext.height) {
        picture = picture_extent(cw, ch);
        dw = picture.width; dh = picture.height;
        if (!dw || !dh) return 0;
    }
    int dx = ((int)g_sext.width - (int)dw) / 2, dy = ((int)g_sext.height - (int)dh) / 2;
    // Count only after the swapchain accepted a present, not when a frame was
    // queued. The framegen images and paused redraws must not inflate source FPS.
    uint32_t k = g_pi++ % 8;
    unsigned fence_bit = 1u << k;
    uint64_t stall_start = mono_ns();
    VkResult fence_result = (g_present_fence_ready & fence_bit) ? VK_SUCCESS :
        present_wait_slot(g_pfence[k],optional?0:VK_REQUIRED_FENCE_WAIT_NS);
    if (fence_result != VK_SUCCESS) {
        if (fence_result==VK_TIMEOUT && window_retiring()) return 0;
        if (!optional || fence_result != VK_TIMEOUT)
            present_fence_failure("presentation slot", fence_result);
        if (period >= 0) present_fence_rejected(source_ticket, with_meta, stall_start, fence_result);
        if (optional) *optional_reason = "generated slot busy";
        return 0;
    }
    g_present_fence_ready |= fence_bit;
    uint64_t stall_fence = mono_ns();
    overlay_upload_retire(k);
    present_cost_retire(k); // the existing slot wait already completed
#ifdef __ANDROID__
    crash_trace_present(DM_TRACE_OUTPUT_COMPLETE, stall_fence,
                        g_trace_outputs[k].ticket, g_trace_outputs[k].id, 0);
    g_trace_outputs[k].ticket = 0;
#endif
    spatial_forget_fence(g_pfence[k]);
    vk_native_present_retire(&g_native_consumers,g_pfence[k]);
    // Retirement can itself consume the optional budget: take a fresh
    // timestamp after overlay, cost and native-consumer retirement.
    if (optional && !dm_present_optional_wait(mono_ns(), optional_deadline_ns, period)) {
        *optional_reason = "generated deadline after fence";
        return 0;
    }
    // Optional output never requests a blocking WSI acquire, regardless
    // of driver. A successful acquire must still be consumed.
    uint64_t acquire_wait = optional ? 0 : dm_present_required_wait(vk_refresh_cycle_ns());
    if (window_retiring()) return 0;
    unsigned acquire_attempts = 0;
    uint64_t acquire_start = mono_ns();
    uint32_t idx; VkResult r = present_acquire_slot(k,acquire_wait,&idx,&acquire_attempts);
    if (r == VK_ERROR_OUT_OF_DATE_KHR && !optional && !window_retiring()) {
        swap_destroy();
        if (window_retiring() || !swap_make()) {
            if (period >= 0) present_acquire_rejected(source_ticket, with_meta, acquire_start, acquire_attempts, r);
            return 0;
        }
        // The recreated surface may have a different extent or orientation.
        // Refit before acquiring: never abandon a successfully acquired image.
        picture = picture_extent(cw, ch);
        dw = picture.width; dh = picture.height;
        if (!dw || !dh) return 0;
        dx = ((int)g_sext.width - (int)dw) / 2;
        dy = ((int)g_sext.height - (int)dh) / 2;
        r = present_acquire_slot(k,acquire_wait,&idx,&acquire_attempts);
    }
    // Keep the same acquired-image transaction and source ownership.
    // A transient lack of a WSI image is backpressure, not permission to
    // abandon a GPU-generated output. Bound exceptional driver failure.
    while (committed && !window_retiring() && dm_present_committed_retry(r==VK_TIMEOUT || r==VK_NOT_READY,
                acquire_attempts,mono_ns()-acquire_start)) {
        // Some Android WSI implementations return NOT_READY immediately
        // despite a positive timeout. Do not burn the retry budget in a
        // tight loop before the next refresh. Bound each requested wait by
        // the remaining transaction budget; no shared queue lock is held.
        uint64_t now=mono_ns();
        uint64_t pause=dm_present_committed_wait(1000000,now-acquire_start);
        if (!pause) break;
        uint64_t due=now+pause;
        struct timespec at={(time_t)(due/1000000000ull),(long)(due%1000000000ull)};
        int sleep_result=clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&at,NULL);
        if (sleep_result && sleep_result!=EINTR) break;
        uint64_t retry_wait=dm_present_committed_wait(acquire_wait,mono_ns()-acquire_start);
        if (!retry_wait || window_retiring()) break;
        r=present_acquire_slot(k,retry_wait,&idx,&acquire_attempts);
    }
    // A committed batch cannot be shortened. Protect the next two real
    // sources after a multi-refresh acquire, irrespective of driver ID.
    if (committed && source_ticket && dm_present_radv_backoff_until(
            acquire_start, mono_ns(), 0, vk_refresh_cycle_ns()))
        g_fg_wsi_relief = 2;
    if (!committed && radv_acquire && source_ticket && period > 0) {
        uint64_t backoff = dm_present_radv_backoff_until(acquire_start, mono_ns(), optional, vk_refresh_cycle_ns());
        if (backoff) {
            radv_optional_backoff = backoff;
            if (vk_pass_dump_user_active())
                VKLOG("[perf] RADV_OPTIONAL_BACKOFF source=%llu kind=%s until_ns=%llu",
                      (unsigned long long)source_ticket, optional ? "generated" : "real",
                      (unsigned long long)backoff);
        }
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR && period >= 0)
        present_acquire_rejected(source_ticket, with_meta, acquire_start, acquire_attempts, r);
    if (r == VK_ERROR_DEVICE_LOST) {
        present_fence_failure("presentation acquire",r);
        return 0;
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR && optional) {
        *optional_reason = "generated swapchain out of date";
        return 0;
    }
    if (r == VK_ERROR_SURFACE_LOST_KHR) {
        if (optional) { *optional_reason = "generated surface lost"; return 0; }
        swap_destroy(); return 0;
    }
    if (r == VK_TIMEOUT || r == VK_NOT_READY) {
        if (optional) *optional_reason = "generated acquire deadline";
        if (committed) {
            if (optional_reason) *optional_reason="committed acquire safety timeout";
            // No image was acquired and the acquire semaphore is unchanged.
            // End this exceptional batch, not the presentation runtime.
            // Actual device/fence failures still retain in-flight resources.
        }
        return 0;
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { VKRED_ONCE(90, "vkAcquireNextImageKHR: %d", r); return 0; }
    // An acquired image must now be consumed even if the deadline expires.
    uint64_t stall_acquire = mono_ns();
    if (committed && source_ticket && period>0)
        dm_present_acquire_note(&g_acquire_history,source_ticket,vk_refresh_cycle_ns(),
                                stall_acquire-acquire_start);
    if (vk_pass_dump_user_active() && source_ticket && period >= 0 && stall_acquire - acquire_start >= 25000000ull) {
        static uint64_t window;
        static unsigned reports;
        uint64_t bucket = source_ticket / 600;
        if (bucket != window) { window = bucket; reports = 0; }
        if (reports < 8) {
            ++reports;
            VKLOG("[perf] PRESENT_ACQUIRE_SLOW source=%llu kind=%s elapsed_ns=%llu timeout_ns=%llu refresh_ns=%llu attempts=%u",
                  (unsigned long long)source_ticket, optional ? "generated" : "real",
                  (unsigned long long)(stall_acquire-acquire_start), (unsigned long long)acquire_wait,
                  (unsigned long long)vk_refresh_cycle_ns(), acquire_attempts);
        }
    }
    int turned = g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;   // composed into g_rot.img, then copied turned into the swapchain image
    VkImage tgt = turned ? g_rot.img : g_simg[idx]; VkImageView tview = turned ? g_rot.view : g_sview[idx];
    VkCommandBuffer cb = g_pcb[k];
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    // Acquisition has signaled (or scheduled a signal of) g_acq[k]. Do not
    // recycle that semaphore after a recording failure without consuming it.
    if (vkBeginCommandBuffer(cb,&bi) != VK_SUCCESS) {
        g_present_failed=1; VKLOG("[RED] presentation command begin failed"); return 0;
    }
    int measure_cost=g_pres_cost_queries&&g_pres_cost.batch&&period>=0;
    if(measure_cost){
        vkCmdResetQueryPool(cb,g_pres_cost_queries,2*k,2);
        vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,g_pres_cost_queries,2*k);
    }
    vk_img_barrier_all(cb);   // after everything submitted before on this queue
    spatial_prepare_present_target(cb, tgt, picture, g_sext);
    if (with_meta) vk_pic_set((float)dx / g_sext.width, (float)dy / g_sext.height, (float)dw / g_sext.width, (float)dh / g_sext.height);
    VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{dx, dy, 0}, {dx + dw, dy + dh, 1}}};
    if (flip_y) { b.srcOffsets[0].y = cy + ch; b.srcOffsets[1].y = cy; }   // lower-left origin: the window image is stored bottom-up (gfx_vk_exec.c)
    int initialize_image = im && im->layout == VK_IMAGE_LAYOUT_UNDEFINED;
    if (initialize_image) { barrier(cb, im->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL); im->layout = VK_IMAGE_LAYOUT_GENERAL; }   // an imported frame buffer, first shown (gl_android.c)
    VkImageLayout lay = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    // Only the presenter's own full, oriented reconstruction has a permanent
    // sampled view. The LSFG path has already reduced its input before flow.
    int want_vivid = dm_vivid_enabled();
    const vkimg_t *output = &g_spatial.image[SP_OUTPUT].texture;
    int reduced = src == output->img && !flip_y && !cx && !cy &&
        (uint32_t)cw == output->w && (uint32_t)ch == output->h &&
        spatial_reduce(cb, tgt, tview, lay, dx, dy, dw, dh, want_vivid);
    int vivid = !reduced && want_vivid && vivid_record(cb, src, crop, flip_y, tgt, tview, dx, dy, dw, dh);
    int exact_copy = !reduced && !vivid && present_exact_copy(im,src,cw,ch,dw,dh,flip_y);
    if (reduced || vivid) lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    else if (exact_copy) {
        VkImageCopy copy = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {cx, cy, 0},
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {dx, dy, 0}, {dw, dh, 1}};
        vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, tgt, lay, 1, &copy);
    } else vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, tgt, lay, 1, &b, VK_FILTER_LINEAR);
    int external = dm_external_active();
    int ovm = external ? 0 : dm_overlay_visible(), menu = external ? -1 : dm_menu_state(), fps = dm_overlay_fps();
    int overlay = (ovm || menu >= 0 || fps) && overlay_ready(cb, k, menu, period < 0) && (V.has_dynrender || ov_fb(idx));
    // A failed overlay retirement has latched presentation failure. Do not
    // submit a partially recorded command buffer or reuse its acquire slot.
    if (g_present_failed) return 0;
    if (overlay) {
        g_overlay_use_slot=(int)k;
        barrier(cb, tgt, lay, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL); lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, tview, lay, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_sext}, 1, 0, 1, &ca, NULL, NULL};
        VkFramebuffer ofb = V.has_dynrender ? VK_NULL_HANDLE : ov_fb(idx);
        if (V.has_dynrender) vkCmdBeginRendering(cb, &ri);
        else { VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, g_ov.rp, ofb, {{0, 0}, g_sext}, 0, NULL};
               vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE); }
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);
        VkViewport vp = {0, 0, (float)g_sext.width, (float)g_sext.height, 0, 1}; VkRect2D sc = {{0, 0}, g_sext};
        vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
        ov_render(cb, ovm, menu, fps);
        if (V.has_dynrender) vkCmdEndRendering(cb); else vkCmdEndRenderPass(cb);
    }
    if (turned) {
        barrier(cb, g_rot.img, lay, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier(cb, g_simg[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo ra = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, g_sview[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo rri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_next}, 1, 0, 1, &ra, NULL, NULL};
        vkCmdBeginRendering(cb, &rri);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rot.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rot.layout, 0, 1, &g_rot.set, 0, NULL);
        VkViewport vp = {0, 0, (float)g_next.width, (float)g_next.height, 0, 1}; VkRect2D sc = {{0, 0}, g_next};
        vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
        // Where each point (u, v) of the panel's image reads the window's picture: the turn the compositor would have made, a quarter turn clockwise for
        // ROTATE_90 (u, v) -> (v, 1 - u), anticlockwise for ROTATE_270 (u, v) -> (1 - v, u)
        static const float cw[6] = {0, 1, -1, 0, 0, 1}, ccw[6] = {0, -1, 1, 0, 1, 0};
        vkCmdPushConstants(cb, g_rot.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof cw, g_pre == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ? cw : ccw);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRendering(cb);
        barrier(cb, g_simg[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    } else barrier(cb, g_simg[idx], lay, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if(measure_cost)vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,g_pres_cost_queries,2*k+1);
    if (vkEndCommandBuffer(cb) != VK_SUCCESS) {
        g_present_failed=1; VKLOG("[RED] presentation command end failed"); return 0;
    }
    // A vivid/rotated frame may first access the acquired image as a color attachment.
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &g_acq[k], &ws, 1, &cb, 1, &g_done_sem[idx]};
    extern pthread_mutex_t g_vk_queue_mu;
    uint64_t stall_record = mono_ns();
    // Both generated and real outputs use the same compositor. Do not
    // discard accumulated mismatch evidence at each interpolation batch.
    // Flexible pacing uses a continuous source clock. Keep the existing
    // committed LSFG path and all acquisition/retry guarantees independent.
    int flexible = g_display.flexible && !committed && !optional && with_meta &&
                   ticket && period > 0 && period <= .1;
    int fifo_candidate = !flexible && !committed && vk_native_fifo_candidate(radv_acquire, source_ticket, period);
    if (source_ticket && period > 0)
        vk_native_fifo_mode(&g_native_fifo, fifo_candidate, g_pace_id + 1);
    int fifo_recovery = fifo_candidate && g_pace_on &&
        vk_native_fifo_recover(&g_native_fifo, g_pace_id + 1, stall_record);
    uint64_t remaining_ns = 0;
    int dependency_timed = !flexible && !committed && period > 0 && V.has_dtiming && g_pace_on && !fifo_recovery;
    vk_replay_dependency dependency = {0};
    // Source-work history takes its own CPU mutex. Snapshot it outside the
    // queue lock, then refresh only retirement evidence after submission.
    if (dependency_timed && source_dependency != g_pfence[k]) {
        vk_replay_dependency vk_replay_source_dependency(uint64_t);
        dependency = vk_replay_source_dependency(source_ticket);
    }
    const unsigned path = (unsigned)exact_copy | ((unsigned)!!vivid << 1) |
        ((unsigned)!!flip_y << 2) | ((unsigned)!!overlay << 3) |
        ((unsigned)(overlay && ovm) << 4) | ((unsigned)(overlay && fps) << 5) |
        ((unsigned)!!with_meta << 6) | ((unsigned)reduced << 7) |
        ((unsigned)(reduced && want_vivid) << 8);
    const vk_pace_cost_key compose_key = {{
        (unsigned)cw, (unsigned)ch, dw, dh, g_sext.width, g_sext.height,
        (unsigned)(im ? im->fmt : VK_FORMAT_R8G8B8A8_UNORM), (unsigned)g_sfmt,
        (unsigned)g_pre, path, (unsigned)(overlay ? menu + 1 : 0),
        (unsigned)initialize_image
    }};
    int compose_measured = 0;
    uint64_t compose_ns = !flexible && !committed && period > 0 && V.has_dtiming && g_pace_on && !fifo_recovery ?
        vk_pace_compose_ns(&g_compose_cost, &compose_key, g_pace_id + 1, g_refresh_ns, &compose_measured) : 0;
    // The presentation owner already waited for this slot and serializes
    // access to its fence. Keep the device call off the shared queue lock.
    g_present_fence_ready &= ~fence_bit;
    if (vkResetFences(V.dev,1,&g_pfence[k]) != VK_SUCCESS) {
        g_present_failed=1; VKLOG("[RED] presentation fence reset failed"); return 0;
    }
    uint64_t stall_poll=mono_ns();
    pthread_mutex_lock(&g_vk_queue_mu);
    uint64_t stall_lock = mono_ns();
    if (vkQueueSubmit(V.q, 1, &si, g_pfence[k])) {
        pthread_mutex_unlock(&g_vk_queue_mu);
        g_present_failed = 1;
        VKRED_ONCE(91, "present submit failed");
        return 0;
    }
    // A successful queue submission owns the source even if WSI rejects it.
    if (im && src==im->img &&
        !vk_native_present_submit(&g_native_consumers,g_pfence[k],im->present_backing))
        die("[vk] native presentation consumer fence invariant");
    uint64_t stall_submit = mono_ns();
    if (dependency_timed)
        remaining_ns = pace_dependencies_remaining(dependency, source_dependency, g_pfence[k]);
    if (measure_cost && dm_present_gpu_submit(&g_pres_cost, k)) {
        g_compose_slot_key[k] = compose_key;
        g_compose_slot_id[k] = g_pace_id + 1;
    }
    g_pace_last_fence = g_pfence[k];
    if (vivid) g_spatial.image[SP_DISPLAY].last_use = g_pfence[k];
    if (src == g_spatial.image[SP_OUTPUT].texture.img)
        g_spatial.image[SP_OUTPUT].last_use = g_pfence[k];
    if (src == g_spatial.image[SP_RESOLVE].texture.img)
        g_spatial.image[SP_RESOLVE].last_use = g_pfence[k];
    // The last real composition is now queued, including all earlier FG
    // and reconstruction reads. Native replay can order its next GPU
    // access behind these commands on V.q, independently of WSI latency.
    // The native lease and per-fence consumers remain owned as before.
    if (with_meta && ticket && period>=0) present_source_submitted(ticket);
    // Submit composition immediately. The present owner still holds
    // g_present_mu, so no other presenter can replace this swapchain or
    // reuse its slot. The submitted semaphore preserves GPU readiness.
    // Release the shared queue mutex during a committed cadence wait so
    // replay can submit while composition runs. Reacquire before WSI.
    uint64_t committed_due=0;
    if (committed || flexible) {
        uint64_t now=mono_ns();
        int drain = recovering || (flexible && (g_pace_source_recovery ||
                    (optional_deadline_ns && now >= optional_deadline_ns)));
        uint64_t due=drain?now:dm_present_committed_due(g_committed_last_present_ns,now,period);
        committed_due=due;
        if (due>now) {
            pthread_mutex_unlock(&g_vk_queue_mu);
            struct timespec at={(time_t)(due/1000000000ull),(long)(due%1000000000ull)};
            while (clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&at,NULL)==EINTR) {}
            pthread_mutex_lock(&g_vk_queue_mu);
        }
    } else g_committed_last_present_ns=0;
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &g_done_sem[idx], 1, &g_swap, &idx, NULL};
    vk_pace_decision decision = {0};
    // An incomplete generated batch carries its existing cutoff to the real
    // output. If it has expired by submission, do not reserve another
    // future display slot. WSI still owns FIFO ordering and GPU readiness.
    int release_optional = !committed && optional_deadline_ns && stall_submit >= optional_deadline_ns;
    int release_phase = !optional && with_meta && ticket &&
        (release_optional || g_pace_source_recovery) && period > 0 && period <= 1.0 &&
        V.has_dtiming && g_swap && g_pace_on && g_refresh_ns && g_pace_anchor;
    VkPresentTimeGOOGLE ptm = {++g_pace_id, period >= 0 ?
        pace_desired(flexible || committed || release_phase || fifo_recovery ? 0.0 : period, remaining_ns, compose_ns, &decision) : 0};
    if (release_phase) decision.action = release_optional ?
        VK_PACE_OPTIONAL_REBASE : VK_PACE_SOURCE_REBASE;
    VkPresentTimesInfoGOOGLE pti = {VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, NULL, 1, &ptm};
    if (V.has_dtiming) pi.pNext = &pti;
    uint64_t refresh_ns = g_refresh_ns;
    uint64_t stall_pace = mono_ns();
#ifdef __ANDROID__
    int trace_output = source_ticket && period >= 0 && dm_crash_trace_available();
    if (trace_output) {
        g_trace_outputs[k].ticket = source_ticket;
        g_trace_outputs[k].id = ptm.presentID;
        dm_crash_trace_record(DM_TRACE_OUTPUT_SUBMIT, stall_submit, source_ticket,
                              ptm.presentID, with_meta != 0);
    }
#endif
    r = vkQueuePresentKHR(V.q, &pi);
    uint64_t stall_present = mono_ns();
    pthread_mutex_unlock(&g_vk_queue_mu);
    if (r >= 0) {
        if (committed || flexible) g_committed_last_present_ns=dm_present_committed_anchor(committed_due,stall_pace,period);
        if (V.has_dtiming)
            present_time_map(ptm.presentID,ticket,source_ticket,stall_pace,stall_present,ptm.desiredPresentTime);
        else
            dm_display_accept_untimed(&g_pres_ids,ticket,source_ticket);
    }
    if (fifo_recovery && r >= 0 && (++g_native_fifo_outputs % 600 == 1) && vk_pass_dump_user_active())
        VKLOG("[perf] NATIVE_FIFO_OUTPUTS source=%llu count=%llu",
              (unsigned long long)source_ticket, (unsigned long long)g_native_fifo_outputs);
    if (source_ticket && period >= 0 && decision.action >= VK_PACE_DEADLINE_REBASE &&
        vk_pass_dump_user_active())
        VKLOG("[perf] PACE_REBASE source=%llu id=%u kind=%s reason=%s grid_ns=%llu earliest_ns=%llu desired_ns=%llu dependency_ns=%llu refresh_ns=%llu wsi_result=%d compose_ns=%llu compose_measured=%d",
            (unsigned long long)source_ticket, ptm.presentID, with_meta ? "real" : "generated",
            decision.action == VK_PACE_SOURCE_REBASE ? "source-discontinuity" :
                decision.action == VK_PACE_OPTIONAL_REBASE ? "optional-cutoff" :
                decision.action == VK_PACE_DEADLINE_REBASE ? "deadline" : "horizon",
            (unsigned long long)decision.grid_ns, (unsigned long long)decision.earliest_ns,
            (unsigned long long)ptm.desiredPresentTime, (unsigned long long)remaining_ns,
            (unsigned long long)refresh_ns, r, (unsigned long long)compose_ns, compose_measured);
#ifdef __ANDROID__
    if (trace_output)
        dm_crash_trace_record(DM_TRACE_WSI_RESULT, stall_present, source_ticket,
                              ptm.presentID, (uint64_t)(int64_t)r);
#endif
    // Only completed WSI calls; early admission/acquire failures have their own counters.
    // Reuse existing timestamps rather than issuing queries or waiting on the GPU.
    if(source_ticket && period>=0 && vk_pass_dump_user_active()) {
        const uint64_t ts[]={stall_start,stall_fence,stall_acquire,stall_record,
            stall_poll,stall_lock,stall_submit,stall_pace,stall_present};
        vk_present_cpu_timing_add(&g_present_cpu[with_meta?0:1],source_ticket,ts,r>=0);
    }
    // Slow calls are attributed individually; no per-frame log traffic or
    // GPU wait is added for healthy presentation.
    if (vk_pass_dump_user_active() && stall_present - stall_start >= 50000000ull)
        VKLOG("[perf] PRESENT_STALL ticket=%llu kind=%s total=%.2f fence=%.2f acquire=%.2f record=%.2f poll=%.2f lock=%.2f submit=%.2f pace=%.2f present=%.2f result=%d",
            (unsigned long long)source_ticket, period < 0 ? "redraw" : with_meta ? "real" : "generated",
            (stall_present-stall_start)/1e6, (stall_fence-stall_start)/1e6,
            (stall_acquire-stall_fence)/1e6, (stall_record-stall_acquire)/1e6,
            (stall_poll-stall_record)/1e6, (stall_lock-stall_poll)/1e6, (stall_submit-stall_lock)/1e6,
            (stall_pace-stall_submit)/1e6, (stall_present-stall_pace)/1e6, r);
    if (r >= 0) {
        hud_count(with_meta, period, mono_ns());
        // Count actual accepted output images, not only base game presents.
        // Generated frames have with_meta=0 and a non-negative period;
        // menu redraws have period<0 and are never included.
        if (period >= 0)
            atomic_fetch_add_explicit(&g_fps_frames, 1, memory_order_relaxed);
    }
    if (r < 0) {
        // The failed present may not have consumed its wait semaphore.
        // Recreate image-owned semaphores instead of signaling one again.
        VKRED_ONCE(92, "vkQueuePresentKHR: %d", r);
        if (r == VK_ERROR_DEVICE_LOST) present_fence_failure("queue present",r);
        else swap_destroy();
    }
    else if (r == VK_SUBOPTIMAL_KHR && g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {   // the device turned over (ROTATE_90 <-> ROTATE_270): a swapchain for the new turn
        VkSurfaceCapabilitiesKHR c;
        VkResult caps_result=vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.pd, g_surf, &c);
        if (caps_result==VK_SUCCESS) {
            if ((c.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) != (VkSurfaceTransformFlagBitsKHR)g_pre) swap_destroy();
        } else if (caps_result==VK_ERROR_SURFACE_LOST_KHR || caps_result==VK_ERROR_OUT_OF_DATE_KHR) {
            swap_destroy();
        } else if (caps_result==VK_ERROR_DEVICE_LOST) {
            present_fence_failure("presentation surface capabilities",caps_result);
        }
    }
    return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
}
// headless frame shots
static int shot_wanted(uint64_t n) {
    static uint64_t until; const char *k = getenv("DM_VK_SHOTS");   // a DM_CTL "env DM_VK_SHOTS=N" line: each of the next N presents (a transition caught frame by frame)
    if (k && atoi(k) > 0) { until = n + (uint64_t)atoi(k); setenv("DM_VK_SHOTS", "0", 1); VKLOG("frame shots: presents %llu to %llu", (unsigned long long)n, (unsigned long long)until - 1); }
    if (n < until) return 1;
    static const char *e; static int init; if (!init) { init = 1; e = getenv("DM_VK_SHOT"); }
    if (!e) return 0;
    for (const char *p = e; *p;) { char *end; unsigned long long v = strtoull(p, &end, 10); if (end == p) break; if (v == n) return 1; p = *end == ',' ? end + 1 : end; }
    return 0;
}
static void shot(vkimg_t *im, uint64_t n) {
    void mtl_sub_begin(void); uint64_t mtl_sub_commit(void); int mtl_wait(uint64_t, uint64_t);
    uint32_t w = im->w, h = im->h; VkBuffer sb; VkDeviceSize so;
    mtl_sub_begin();
    if (!vk_sub_open()) return;
    uint8_t *p = vk_scratch((VkDeviceSize)w * h * 4, 16, &sb, &so);
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    VkBufferImageCopy c = {so, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sb, 1, &c);
    if (!mtl_wait(mtl_sub_commit(), ~0ull)) return;
    const char *dir = getenv("DM_VK_SHOT_DIR"); if (!dir) dir = getenv("DM_ROOT"); if (!dir) dir = ".";
    char path[1024]; snprintf(path, sizeof path, "%s/frame_%06llu.ppm", dir, (unsigned long long)n);
    FILE *f = fopen(path, "wb");
    if (!f) { VKLOG("[RED] cannot write %s", path); return; }
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    int bgra = im->fmt == VK_FORMAT_B8G8R8A8_UNORM || im->fmt == VK_FORMAT_B8G8R8A8_SRGB;
    uint8_t *row = malloc((size_t)w * 3);
    for (uint32_t y = 0; y < h; y++) { const uint8_t *s = p + (size_t)y * w * 4; for (uint32_t x = 0; x < w; x++) { row[3 * x] = s[4 * x + (bgra ? 2 : 0)]; row[3 * x + 1] = s[4 * x + 1]; row[3 * x + 2] = s[4 * x + (bgra ? 0 : 2)]; } fwrite(row, 1, (size_t)w * 3, f); }
    free(row); fclose(f);
    VKLOG("frame %llu written to %s (%ux%u)", (unsigned long long)n, path, w, h);
}
// Replay publishes at most one candidate before the next NVN present.
static struct {
    vk_reconstruction_input input;
    VkImage display;
    uint64_t written;
} g_physical_offer;

void vk_present_offer_physical(const vkimg_t *src, const vkimg_t *display) {
    if (dm_spatial_mode() == SP_NATIVE || !dm_front_window()) return;
    vk_rs_variant *v = src->rs_backing;
    atomic_fetch_add(&v->refs, 1);
    vk_rs_variant_destroy(g_physical_offer.input.backing);
    g_physical_offer.input = (vk_reconstruction_input){
        .backing = v,
        .physical = {v->physical_w, v->physical_h},
        .logical = {display->w, display->h},
        .valid = {{0, 0}, {v->physical_w, v->physical_h}},
        .sampled = (src->usage & VK_IMAGE_USAGE_SAMPLED_BIT) ? v->view : VK_NULL_HANDLE,
        .format = src->fmt,
        .layout = src->layout,
    };
    g_physical_offer.display = display->img;
    g_physical_offer.written = display->wseq;
}

static vk_reconstruction_input take_physical_offer(const vkimg_t *im, uint64_t ticket) {
    vk_reconstruction_input input = g_physical_offer.input;
    g_physical_offer.input.backing = NULL;
    if (!im || im->img != g_physical_offer.display || im->wseq != g_physical_offer.written ||
        im->fmt != input.format || im->novl || im->packaged || im->lin_mem) {
        vk_rs_variant_destroy(input.backing);
        return (vk_reconstruction_input){0};
    }
    input.ticket = ticket;
    input.flip_y = vk_window_bottom_up();
    return input;
}

static pthread_mutex_t g_present_mu = PTHREAD_MUTEX_INITIALIZER;   // the swapchain against the window going away (vk_window_lost, on the main thread)
static void present_drop_last(void);
void vk_window_lost(void) {
    __atomic_add_fetch(&g_window_losses, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_present_mu);
    swap_destroy();
    if (!g_swap) {
        spatial_drop_images();
        present_native_collect();
    }
    present_drop_last();
    g_win = NULL;
    g_fg_wsi_relief = 0;
    __atomic_sub_fetch(&g_window_losses, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_present_mu);
}
// The present thread: mtl_present only queues the frame and returns (as on Apple), so the game thread never waits in vkAcquireNextImageKHR or on the
// swapchain's fences (a FIFO swapchain blocks there until a vsync); the window texture is not drawn again before its blit, because NVN's acquire waits for
// its ticket (mtl_present_wait), and the blit's submission comes after the frame's own on the one queue. DM_VK_SYNC_PRESENT=1 presents on the game thread.
#define PQ_N 4
static struct {
    vkimg_t *im; // external GL image only in queued storage
    vkimg_t native; // immutable native source metadata and transferred lease
    int crop[4], has_crop, docked, flip_y;
    unsigned replay_flags;
    uint64_t n, source_ns, lifecycle_epoch;
    double period;
    dm_present_queue_trace trace;
    vk_reconstruction_input physical;
} g_pq[PQ_N];
// Protected by g_present_mu, including window destruction.
static typeof(g_pq[0]) g_last_present;
static void present_drop_last(void) {
    vk_rs_variant_destroy(g_last_present.native.present_backing);
    memset(&g_last_present,0,sizeof g_last_present);
}
static uint64_t g_pq_head, g_pq_tail, g_pq_done;   // queued [tail, head), jobs up to g_pq_done fully retired
static dm_present_source g_pq_source;
static pthread_mutex_t g_pq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pq_cv;
static pthread_once_t g_pq_cv_once = PTHREAD_ONCE_INIT;
static void present_queue_cv_init(void) {
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr)) die("[vk] presentation condition attributes");
    int rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (!rc) rc = pthread_cond_init(&g_pq_cv, &attr);
    pthread_condattr_destroy(&attr);
    if (rc) die("[vk] monotonic presentation condition initialization");
}
static void present_queue_cv_ready(void) {
    if (pthread_once(&g_pq_cv_once, present_queue_cv_init)) die("[vk] presentation condition initialization");
}
static void present_source_submitted(uint64_t ticket) {
    // No call site holds g_pq_mu while acquiring g_vk_queue_mu or
    // g_present_mu. Full job retirement and queue occupancy are unchanged.
    pthread_mutex_lock(&g_pq_mu);
    if (dm_present_source_submit(&g_pq_source,ticket))
        pthread_cond_broadcast(&g_pq_cv);
    pthread_mutex_unlock(&g_pq_mu);
}
// While the game is held (the pause menu) no frame comes: dm_overlay_redraw presents the last one again with what the overlay now shows.
static _Atomic int g_redraw;
void dm_overlay_redraw(void) { present_queue_cv_ready(); atomic_store(&g_redraw, 1); pthread_mutex_lock(&g_pq_mu); pthread_cond_broadcast(&g_pq_cv); pthread_mutex_unlock(&g_pq_mu); }

void vk_fg_fence_retired(VkFence fence) {
    spatial_forget_fence(fence);
    vk_native_present_retire(&g_native_consumers,fence);
}

static int reconstruction_pressure(dm_flow_cadence cadence, uint64_t ticket) {
    // Present thread, or synchronous presentation, under g_present_mu.
    static uint64_t seen_slip;
    int missed = g_pace_real_slip > seen_slip;
    seen_slip = g_pace_real_slip;
    pthread_mutex_lock(&g_pq_mu);
    unsigned occupied = (unsigned)(g_pq_head - g_pq_tail);
    unsigned queued = dm_flow_waiting_sources(occupied, occupied &&
        g_pq[g_pq_tail % PQ_N].n == ticket);
    pthread_mutex_unlock(&g_pq_mu);
    if (dm_spatial_mode()==SP_SGSR2) {
        dm_fg_pressure_report pressure=vk_fg_pressure_snapshot();
        if (dm_recon_pressure_critical(&pressure)) return DM_FLOW_PRESSURE_CRITICAL;
    }
    uint32_t cpu_us,gpu_us;
    // Only affirmative source-matched work can add pressure. Missing GPU
    // measurements never increase the prospective headroom allowance.
    (void)vk_replay_source_load_us(ticket,&cpu_us,&gpu_us);
    int pressure=dm_flow_frame_stressed(cadence.period_us,cpu_us,gpu_us,queued,missed)?DM_FLOW_PRESSURE_CADENCE:0;
    if(dm_flow_gpu_stressed(cadence.period_us,gpu_us))pressure|=DM_FLOW_PRESSURE_GPU;
    return pressure;
}

static void present_window(vkimg_t *im, const int *crop, double period, uint64_t ticket, int redraw,
                           uint64_t source_ns, int docked, int flip_y, unsigned replay_flags, uint64_t lifecycle_epoch,
                           const vk_reconstruction_input *physical) {
    if (g_present_failed || vk_replay_failure()) return;
    if (g_spatial.live_sources) spatial_collect_sources();
    if (!redraw) {
        VkFormat want = present_window_format(im->fmt);
        if (want != g_want) {
            g_want = want;
            swap_destroy();
        }
    }
    if (!swap_make()) return;
    present_cost_collect();
    int raw[4] = {crop ? crop[0] : 0, crop ? crop[1] : 0,
        crop && crop[2] ? crop[2] : (int)im->w, crop && crop[3] ? crop[3] : (int)im->h};
    VkExtent2D picture = picture_extent(raw[2], raw[3]);
    if (!picture.width || !picture.height) return;
    // The drawable remains the only presentation/overlay rectangle. A target
    // above it is offscreen supersampling, not a swapchain resize request.
    int output_height = dm_recon_output_height();
    VkExtent2D target = picture;
    if (!redraw && dm_spatial_mode() != SP_NATIVE)
        dm_recon_target_extent((uint32_t)raw[2], (uint32_t)raw[3],
            picture.width, picture.height, output_height, &target.width, &target.height);

    unsigned source_reset = 0;
    dm_flow_cadence cadence={0};
    dm_recon_cost_key headroom_key={0};
    int headroom_valid=0,headroom_fg=0,headroom_scale=0;
    spatial_image *reconstructed = NULL;
    int needs_fg_resolve = 0;
    if (redraw) {
        if (ticket && g_spatial.ticket == ticket) reconstructed = &g_spatial.image[SP_OUTPUT];
    } else if (period >= 0) {
        // A guest crop can carry engine dynamic-resolution information.
        // Keep the existing native image path for anything but the full copy.
        int full = !raw[0] && !raw[1] && raw[2] == (int)im->w && raw[3] == (int)im->h;
        dm_recon_source frame = {.ticket=ticket, .source_ns=source_ns, .lifecycle_epoch=lifecycle_epoch,
            .width=im->w, .height=im->h, .output_w=target.width, .output_h=target.height,
            .format=(uint32_t)im->fmt, .crop={raw[0],raw[1],raw[2],raw[3]},
            .flip_y=flip_y, .docked=docked};
        if (!dm_recon_source_accept(&g_recon_source, &frame, &source_reset)) return;
        if (source_reset) {
            vk_quality_recovery_fg_cancel();
            vk_quality_recovery_temporal_cancel();
            dm_source_budget_clear(&g_source_budget);
            dm_recon_headroom_clear(&g_recon_headroom);
            present_cost_reset();
            if (source_reset & DM_RECON_SOURCE_PAUSE) {
                // Keep pre-pause feedback for accounting, never for the new grid.
                g_pace_target = g_pace_ideal = g_pace_anchor = 0;
                g_pace_anchor_first = g_pace_id + 1;
                vk_native_fifo_refresh_epoch(&g_native_fifo,g_pace_anchor_first);
                atomic_store(&g_hud_last_ns, 0);
                g_committed_last_present_ns=0;
                g_pace_source_recovery = 0;
            } else if (source_reset & (DM_RECON_SOURCE_GAP | DM_RECON_SOURCE_STALL)) {
                g_pace_source_recovery = 1;
            }
            // A failed oversized target must not suppress a new smaller one.
            if (source_reset & (DM_RECON_SOURCE_GEOMETRY | DM_RECON_SOURCE_MODE |
                                DM_RECON_SOURCE_SURFACE | DM_RECON_SOURCE_ENCODING)) {
                g_spatial.retry_after = 0;
                g_spatial.rcas_retry_after = 0;
            }
            g_flow.ticket = 0;
            g_flow.last_real_ticket = 0;
            dm_flow_budget_source_reset(&g_flow.policy,source_reset);
        }
        // Poll once per admitted source, before reconstruction, FG or acquiring
        // a swapchain image. A slow WSI history query must not hold an acquired
        // image or consume a separate deadline on each generated output.
        pace_poll(ticket);
        // Match LSFG's source-rate cap. This is not measured GPU headroom.
        extern int dm_perf_rate_fps(void);
        cadence = dm_flow_cadence_estimate(period, dm_perf_rate_fps());
        // Quantize the workload key, not the budget, to avoid tiny period jitter.
        g_spatial.flow_cadence_us = ((cadence.period_us + 500u) / 1000u) * 1000u;
        g_spatial.flow_budget_ms = cadence.budget_ms;
        g_spatial.flow_pressure = reconstruction_pressure(cadence, ticket);
        int guest_pressure=g_spatial.flow_pressure & (DM_FLOW_PRESSURE_CADENCE|DM_FLOW_PRESSURE_CRITICAL);
        vk_pipeline_prewarm_source(ticket,lifecycle_epoch,guest_pressure||source_reset||!cadence.period_us);
        // Only the separate present reconstruction can consume this allowance.
        // For a replay-integrated pass the replay total already includes GSR2.
        // Physical scaling has additional geometry identity; retain the nominal
        // policy until that path can supply its own exact cost key.
        if (dm_spatial_mode()==SP_SGSR2 && cadence.period_us && !physical &&
            !(replay_flags&SP_REPLAY_TEMPORAL)) {
            dm_fg_decision prior=dm_fg_last_decision();
            headroom_fg=dm_fg_wants_input();
            headroom_scale=headroom_fg?prior.active_flow:0;
            headroom_valid=!headroom_fg||(!prior.graph_phase&&headroom_scale>0);
            headroom_key=(dm_recon_cost_key){{dm_fg_budget_signature(),
                ((uint64_t)im->w<<32)|im->h,
                ((uint64_t)(uint32_t)raw[0]<<32)|(uint32_t)raw[1],
                ((uint64_t)(uint32_t)raw[2]<<32)|(uint32_t)raw[3],
                ((uint64_t)target.width<<32)|target.height,
                ((uint64_t)picture.width<<32)|picture.height,
                ((uint64_t)(unsigned)im->fmt<<32)|(unsigned)g_sfmt,
                ((uint64_t)g_spatial.flow_cadence_us<<32)|(unsigned)dm_spatial_mode(),
                ((uint64_t)replay_flags<<32)|(unsigned)dm_fsr_sharpness(),
                ((uint64_t)(unsigned)dm_menu_rs_recorded()<<32)|((unsigned)docked<<1)|(unsigned)!!flip_y,
                ((uint64_t)(unsigned)headroom_scale<<32)|(unsigned)headroom_fg,
                lifecycle_epoch,vk_refresh_cycle_ns()}};
            if(headroom_valid) {
                dm_recon_limit limit=dm_recon_headroom_limit(&g_recon_headroom,ticket,&headroom_key,
                    cadence.period_us/1000.0,cadence.budget_ms,vk_replay_source_ms);
                g_spatial.flow_budget_ms=limit.ms;
                if(limit.stressed)g_spatial.flow_pressure|=DM_FLOW_PRESSURE_CADENCE|DM_FLOW_PRESSURE_GPU;
            }
        }
        vk_guest_flow_feedback(ticket,lifecycle_epoch,cadence.period_us,guest_pressure);
        needs_fg_resolve = target.width >= picture.width && target.height >= picture.height &&
            (target.width > picture.width || target.height > picture.height);
        g_spatial.supersampling = needs_fg_resolve;
        g_spatial.resolve_extent = needs_fg_resolve && cadence.period_us && dm_fg_wants_input() ?
            picture : (VkExtent2D){0};
        g_spatial.explicit_target = output_height > 0;
        g_spatial.replay_flags = replay_flags;
        reconstructed = spatial_reconstruct(im, raw, flip_y, target.width, target.height, ticket,
                                           full ? physical : NULL);
    }

    spatial_image *resolved = reconstructed ? spatial_display_resolved(ticket) : NULL;
    spatial_image *real_image = resolved ? resolved : reconstructed;
    vkimg_t *source = real_image ? &real_image->texture : im;
    int full[4] = {0, 0, (int)source->w, (int)source->h};
    const int *rect = reconstructed ? full : raw;
    if (reconstructed) flip_y = 0;
    if (redraw || period < 0) {
        present_one(source, source->img, rect, picture, flip_y, -1, 0, 1, 0, 0, NULL, VK_NULL_HANDLE);
        return;
    }

    VkImage gen[3] = {0};
    double hold = 0, out_period = 0;
    VkFence fg_fence = VK_NULL_HANDLE;
    unsigned encoding = (unsigned)source->fmt * 1024u;
    if (reconstructed) encoding += g_spatial.encoding;
    // Include replay changes even when the final image needs no extra pass.
    encoding = (encoding * 8u + (unsigned)dm_spatial_mode()) * 4u + spatial_replay_bits(replay_flags);
    encoding = encoding * 128u + spatial_replay_sharpness(replay_flags);
    // Both consumers use the display-oriented resolve when it exists.
    // A failed resolve preserves the offscreen real result and skips FG.
    vkimg_t *fg_source = needs_fg_resolve && reconstructed && !resolved ? NULL : source;
    // Use unsharpened pixels for motion only. The history pair used by
    // Generate retains the exact displayed color and sharpness. A separate
    // display resolve changes the grid, so keep its existing matched path.
    VkImageView motion_view = fg_source && reconstructed && !resolved &&
        g_spatial.ticket == ticket ? g_spatial.motion_view : VK_NULL_HANDLE;
    int motion_native = motion_view && g_spatial.motion_native;
    encoding = encoding * 2u + (motion_view != VK_NULL_HANDLE);
    // Coordinate before FG recording, not after presentation: a pending
    // graph must not activate with evidence from a previous workload.
    unsigned recorded_scale=dm_menu_rs_recorded();
    uint64_t fg_workload=((uint64_t)target.width<<32)|target.height;
    fg_workload=fg_workload*131u+(unsigned)spatial_active;
    fg_workload=fg_workload*131u+(unsigned)docked;
    fg_workload=fg_workload*131u+spatial_replay_bits(replay_flags);
    fg_workload=fg_workload*131u+(unsigned)dm_spatial_mode();
    fg_workload=fg_workload*131u+(nx_rs_recorded_passes(recorded_scale)?nx_rs_percent(recorded_scale):100);
    fg_workload=fg_workload*131u+g_spatial.report_input.width;
    fg_workload=fg_workload*131u+g_spatial.report_input.height;
    fg_workload=fg_workload*131u+(unsigned)g_spatial.report_physical;
    fg_workload=fg_workload*131u+g_spatial.flow_cadence_us;
    fg_workload=fg_workload*131u+encoding;
    // Associate completed reconstruction only with its original source.
    // The replay total already includes any replay-integrated temporal pass.
    dm_source_budget_recon(&g_source_budget,g_spatial.measured_ticket,g_spatial.measured_mode,
        g_spatial.measured_output.width,g_spatial.measured_output.height,g_spatial.gpu_ms);
    // Match the submitted reconstruction extent, not the requested target.
    // Native-size RCAS can render at the source crop while target is display-sized.
    dm_source_budget_begin(&g_source_budget,ticket,fg_workload,cadence.period_us/1000.0,
        reconstructed!=NULL,spatial_active,
        reconstructed?reconstructed->texture.w:target.width,
        reconstructed?reconstructed->texture.h:target.height);
    int temporal_fallback=dm_spatial_mode()==SP_SGSR2 && spatial_active!=SP_SGSR2 && !(replay_flags&SP_REPLAY_TEMPORAL);
    // A successful, stable GSR1 submission deferred only by recovery
    // ownership is not evidence of pressure. Do not let it cancel the FG
    // owner that caused the deferral. All other fallback reasons still veto.
    int coordination_only=temporal_fallback && spatial_active==SP_SGSR1 &&
        ticket && reconstructed && fg_source && g_spatial.coordination_deferred_ticket==ticket;
    dm_fg_prepare_workload(fg_workload,source_ns,source_reset||g_spatial.flow_pressure||
        dm_fg_temporal_blocked(temporal_fallback,coordination_only,ticket,
            g_spatial.temporal_inapplicable_ticket,fg_source!=NULL));
    int integrated=(replay_flags&SP_REPLAY_TEMPORAL)!=0;
    int fg_capacity_check=dm_fg_wants_input();
    // After rejected real output or source discontinuity, first prove
    // that WSI accepts a real image again. Zero capacity retains FG seed
    // history without committing optional work ahead of recovery.
    if (fg_capacity_check && !g_pace_source_recovery) g_pi=dm_present_batch_cursor(g_pi,g_present_fence_ready);
    unsigned fg_capacity=fg_capacity_check?(g_pace_source_recovery?0:dm_present_preflight_capacity(g_pi,present_slot_ready)):3;
    if (g_fg_wsi_relief) {
        --g_fg_wsi_relief;
        if (fg_capacity_check) fg_capacity=0;
    }
    dm_fg_set_present_capacity(fg_capacity);
    dm_fg_set_present_compose_ns(fg_capacity_check?dm_present_service_ns(
        &g_acquire_history,ticket,vk_refresh_cycle_ns(),present_fg_compose_cost(rect[2],rect[3],picture)):0);
    int ng = dm_fg_frame(fg_source, rect, flip_y, encoding, source_reset, period, gen, &hold, &out_period, &fg_fence,
                         motion_view, motion_native);
    vk_quality_recovery_fg_busy(dm_fg_quality_busy());
    if (fg_fence && fg_source &&
        !vk_native_present_submit(&g_native_consumers,fg_fence,
            motion_native ? im->present_backing : fg_source->present_backing))
        die("[vk] native FG consumer fence invariant");
    if (real_image && fg_fence) real_image->last_use = fg_fence;
    if (motion_view && !motion_native && fg_fence)
        g_spatial.image[SP_INTERMEDIATE].last_use = fg_fence;
    // Successful reconstruction owns a separate output. Its submission
    // and any FG input reads are already queued, with the source leases
    // retained. The following WSI batch only consumes the separate
    // reconstruction/FG images, not the original native texture.
    if (im->present_backing && real_image && source->img &&
        source->img!=im->img && g_spatial.ticket==ticket)
        present_source_submitted(ticket);
    atomic_store(&g_fg_out_ns, out_period > 0 ? (uint64_t)(out_period * 1e9) : 0);
    atomic_store(&g_fg_images, ng > 0 ? ng + 1 : 1);
    const int capture = vk_pass_dump_user_active();
    static int display_capture_active;
    int display_report = capture && (!display_capture_active || ticket%60==0);
    display_capture_active = capture;
    if(!capture) { g_present_cpu[0]=(vk_present_cpu_timing){0}; g_present_cpu[1]=(vk_present_cpu_timing){0}; memset(g_present_reject,0,sizeof g_present_reject); }
    vk_capture_scale_present_sample sample;
    if (capture) {
        dm_fg_decision fd=dm_fg_last_decision();
        sample = (vk_capture_scale_present_sample){
            .fg_reason=fd.reason,.fg_period_ms=fd.period_ms,.fg_measured_ms=fd.measured_ms,.fg_hold_ms=hold*1000.0,
            .fg_refresh_ns=fd.refresh_ns,.fg_planned=fd.planned,.fg_warm_streak=fd.warm_streak,
            .fg_requested_flow=fd.requested_flow,.fg_active_flow=fd.active_flow,
             .fg_submission_serial=fd.submission_serial,.fg_timing=fd.timing,
            .fg_graph_phase=fd.graph_phase,.fg_pending_flow=fd.pending_flow,
            .fg_seed_policy=fd.seed_policy,.fg_seed_count=fd.seed_count,
            .fg_active_bytes=fd.active_bytes,.fg_extra_bytes=fd.extra_bytes,.fg_build_limit=fd.build_limit,
            .requested = spatial_requested, .active = spatial_active,
            .physical = g_spatial.report_physical, .generated = ng,
            .source_w = g_spatial.report_input.width, .source_h = g_spatial.report_input.height,
            .output_w = target.width, .output_h = target.height,
            .display_w = picture.width, .display_h = picture.height,
            .actual_w = reconstructed ? reconstructed->texture.w : 0,
            .actual_h = reconstructed ? reconstructed->texture.h : 0,
            .guest_w = im->w, .guest_h = im->h,
            .crop = {raw[0], raw[1], raw[2], raw[3]},
            .final_source_w = (unsigned)rect[2], .final_source_h = (unsigned)rect[3],
            .drawable_w = g_sext.width, .drawable_h = g_sext.height,
            .swapchain_w = g_next.width, .swapchain_h = g_next.height,
            .reconstruction_submitted = reconstructed != NULL,
            .reconstruction_recorded = g_spatial.report_recorded,
            .completed_ticket = g_spatial.report_completed_ticket,
            .allocated_w = g_spatial.report_allocated.width,
            .allocated_h = g_spatial.report_allocated.height,
            .scene_image = (uint64_t)(uintptr_t)g_spatial.report_image,
            .guest_image = (uint64_t)(uintptr_t)im->img,
            .scene_crop = {g_spatial.report_crop[0], g_spatial.report_crop[1],
                           g_spatial.report_crop[2], g_spatial.report_crop[3]},
            .output_height = output_height,
            .supersampling = reconstructed && target.width >= picture.width && target.height >= picture.height &&
                (target.width > picture.width || target.height > picture.height),
            .timing_ticket = g_spatial.measured_ticket, .gpu_ms = g_spatial.gpu_ms, .reason = spatial_reason,
            .timing_mode = g_spatial.measured_mode,
            .timing_iw = g_spatial.measured_input.width, .timing_ih = g_spatial.measured_input.height,
            .timing_ow = g_spatial.measured_output.width, .timing_oh = g_spatial.measured_output.height,
            .timing_budget_ms = g_spatial.measured_budget, .timing_cadence_us = g_spatial.measured_cadence,
            .timing_generation = g_spatial.measured_epoch,
            .sharpness_requested = g_spatial.report_sharpness_requested,
            .sharpness_applied = g_spatial.report_sharpness_applied,
            .source_ns = source_ns, .source_reset = source_reset, .docked = docked,
            .lifecycle_epoch = lifecycle_epoch,
            .alloc_attempts = g_spatial.report_alloc_attempts, .allocations = g_spatial.report_allocations,
            .alloc_waits = g_spatial.report_alloc_waits, .alloc_wait_ns = g_spatial.report_alloc_wait_ns,
            .slot_wait_ns = g_spatial.report_slot_wait_ns,
            .timing_history_epoch = g_spatial.measured_history_epoch,
            .timing_history_reset = g_spatial.measured_history_reset,
            .stage_ms = {g_spatial.measured_stage_ms[0], g_spatial.measured_stage_ms[1],
                         g_spatial.measured_stage_ms[2], g_spatial.measured_stage_ms[3]},
        };
    }
    VkFence source_dependency = fg_fence ? fg_fence : real_image ? real_image->last_use : VK_NULL_HANDLE;
    int generated_rect[4] = {0, 0, rect[2], rect[3]};
    int accepted_generated = 0;
    const char *optional_reason = NULL;
    present_cost_begin(ticket);
    // Generation has already committed these images. The present owner
    // retains them in this transaction until all are accepted, or a
    // reported exceptional WSI/device failure terminates the batch.
    // Preflight may limit work BEFORE generation, never afterward.
    for (unsigned g=0;g<(unsigned)ng;g++) {
        if (!present_one(NULL, gen[g],generated_rect,picture,0,hold,0,0,
                ticket,DM_PRESENT_COMMITTED_BATCH,&optional_reason,source_dependency)) {
            VKLOG("[RED] committed LSFG batch interrupted source=%llu accepted=%d generated=%d reason=%s",
                  (unsigned long long)ticket,accepted_generated,ng,optional_reason?optional_reason:"WSI failure");
            break;
        }
        ++accepted_generated;
    }
    // Reuse a known-ready slot for real-only sources without extra driver
    // polls. Committed generated prefixes retain their contiguous slots.
    if (!ng) g_pi=dm_present_ready_cursor(g_pi,g_present_fence_ready);
    // FG preflight may have found no cached proof; retain its existing
    // bounded search for a later ready real slot.
    if (!ng && (!fg_capacity_check || !fg_capacity) && !(g_present_fence_ready & (1u << (g_pi%8))) && !present_slot_ready(g_pi%8)) {
        struct dm_present_slot_plan slots=dm_present_reserve_real(g_pi,3,present_slot_ready);
        if (slots.reserved) g_pi=slots.real_cursor;
    }
    // Warmup and seed-only sources still belong to the enabled LSFG
    // cadence. Use the whole source period, not a second pacing policy.
    int accepted_real=0;
    if (accepted_generated==ng) {
        // Keep original source time for motion/cadence and FG freshness.
        // If the optional deadline has already passed, let real-only
        // output drain the queue rather than sleeping for another period.
        double source_period=cadence.period_us?cadence.period_us/1e6:period;
        int recover_real=!ng && fg_capacity_check &&
            (g_pace_source_recovery || dm_present_recovery_needed(source_ns,mono_ns(),source_period));
        accepted_real=present_one(source,source->img,rect,picture,flip_y,
            ng?hold:period,ticket,1,ticket,
            recover_real?DM_PRESENT_RECOVERY_BATCH:
            (ng || fg_capacity_check)?DM_PRESENT_COMMITTED_BATCH:0,NULL,source_dependency);
        if (ng && !accepted_real)
            VKLOG("[RED] committed LSFG real output failed source=%llu generated=%d",
                  (unsigned long long)ticket,ng);
    }
    g_pace_source_recovery = !accepted_real;
    // Keep the in-flight count while composing the batch, but do not let
    // an interrupted source classify the next source's queue wait as FG
    // pacing. Refresh voting uses its separate, hysteretic out_period.
    if (!accepted_real) {
        atomic_store(&g_fg_images,1);
        g_committed_last_present_ns=0;
    }
    // Retired FG cost belongs to its original serial, even if this source
    // changed settings or did not generate. Seed/transition intervals with
    // unmeasured work cannot become optimistic headroom evidence.
    dm_fg_decision cost_decision=dm_fg_last_decision();
    dm_fg_timing execution=cost_decision.execution;
    if(execution.valid)dm_recon_headroom_complete(&g_recon_headroom,execution.serial,
        execution.scale,execution.width,execution.height,execution.generated,execution.total_ms);
    // An enabled graph is not proof of a submission. Seed-only work has
    // a fence/serial even with no generated output; a genuinely suppressed
    // source has neither. Use actual recorded work rather than the plan.
    // Keep the prospective workload restricted to a stable matching graph.
    int fg_submitted=fg_fence!=VK_NULL_HANDLE;
    if(headroom_valid&&accepted_real&&headroom_key.words[0]==dm_fg_budget_signature()&&
       headroom_fg==dm_fg_wants_input()&&headroom_key.words[12]==vk_refresh_cycle_ns()&&
       (!headroom_fg?(!fg_submitted&&!ng):
        (!cost_decision.graph_phase&&cost_decision.active_flow==headroom_scale))) {
        dm_recon_headroom_begin(&g_recon_headroom,ticket,&headroom_key,fg_submitted,
            cost_decision.submission_serial,(unsigned)headroom_scale,(unsigned)rect[2],(unsigned)rect[3],(unsigned)ng,
            headroom_fg,cost_decision.planned,(unsigned)accepted_generated);
    }
    uint64_t guest_fg_completed=0;
    if(execution.valid)guest_fg_completed=dm_source_budget_fg_complete(&g_source_budget,
        execution.serial,execution.scale,execution.width,execution.height,
        execution.generated,execution.total_ms);
    dm_source_budget_track_fg(&g_source_budget,ticket,lifecycle_epoch,integrated,fg_fence!=VK_NULL_HANDLE,
        cost_decision.submission_serial,(unsigned)cost_decision.active_flow,
        (unsigned)rect[2],(unsigned)rect[3],(unsigned)ng);
    // A separate reconstruction query and the FG serial may retire in
    // either order. Publish only after both have joined the original row.
    const uint64_t candidates[]={ticket,g_spatial.measured_ticket,guest_fg_completed};
    for(unsigned i=0;i<sizeof candidates/sizeof candidates[0];i++) {
        uint64_t epoch=0;
        double external=dm_source_budget_guest_external(&g_source_budget,candidates[i],&epoch);
        if(isfinite(external))vk_guest_flow_external_cost(candidates[i],epoch,external);
    }
    present_cost_close(ticket);
    adpf_publish_recent(ticket);
    // The governor joins the retired FG serial's own source ticket with
    // completed replay and separately submitted reconstruction timing.
    dm_fg_shadow_present(accepted_real,accepted_generated,ticket,fg_workload);
    vk_quality_recovery_fg_busy(dm_fg_quality_busy());
    if(dm_fg_menu_publish(&g_menu_fg,accepted_real,dm_fg_last_decision().active_flow))g_ov.panel=-1;
    if (dm_recon_menu_publish(&g_menu_recon,accepted_real,spatial_active,
            reconstructed!=NULL,spatial_replay_bits(replay_flags),
            reconstructed?reconstructed->texture.w:(unsigned)raw[2],
            reconstructed?reconstructed->texture.h:(unsigned)raw[3]))
        g_ov.panel=-1; // re-rasterize even when the settings bits did not change
    if (capture) {
        sample.present_accepted = accepted_real;
        sample.generated_accepted = accepted_generated;
        sample.fg_present_reason = !ng ? "no generated submission" : accepted_generated==ng ? "all generated accepted" : optional_reason;
        sample.fg_governor=dm_fg_last_decision().governor;
        if(ticket && display_report) present_display_report(ticket);
        if(ticket && ticket%600==0) present_cpu_report();
        vk_capture_scale_present(ticket, sample);
    }
}

static void *present_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk present"); crash_thread_init();
#ifdef __ANDROID__
    dm_perf_critical_thread(DM_ADPF_WORKER_PRESENT,1);
#endif
    for (;;) {
        pthread_mutex_lock(&g_pq_mu);
        while (g_pq_tail == g_pq_head && !atomic_load(&g_redraw)) pthread_cond_wait(&g_pq_cv, &g_pq_mu);
        if (g_pq_tail == g_pq_head) {   // a redraw, no new frame
            atomic_store(&g_redraw, 0);
            pthread_mutex_unlock(&g_pq_mu);
            pthread_mutex_lock(&g_present_mu);
            typeof(g_pq[0]) *last=&g_last_present;
            if (last->im)
                present_window(last->im, last->has_crop ? last->crop : NULL, -1, last->n, 1,
                               last->source_ns, last->docked, last->flip_y, last->replay_flags, last->lifecycle_epoch, NULL);
            pthread_mutex_unlock(&g_present_mu);
            continue;
        }
        typeof(g_pq[0]) e = g_pq[g_pq_tail % PQ_N];
        if (e.native.present_backing) e.im=&e.native;
        dm_present_source_begin(&g_pq_source,e.n,e.native.present_backing!=NULL);
        // Ownership moved to this local entry, not the ring slot.
        g_pq[g_pq_tail % PQ_N].native.present_backing=NULL;
        g_pq[g_pq_tail % PQ_N].physical.backing=NULL;
        if (e.trace.source_ns) {
            e.trace.dequeue_ns = mono_ns();
            e.trace.dequeue_occupied = (unsigned)(g_pq_head - g_pq_tail);
            e.trace.oldest_dequeue_age_ns = dm_present_queue_age(e.trace.dequeue_ns, e.source_ns, e.trace.dequeue_occupied);
        }
        pthread_mutex_unlock(&g_pq_mu);
        if (e.im) {
            pthread_mutex_lock(&g_present_mu);
            // Old queued tickets still retire in FIFO order, but cannot seed
            // a new lifecycle or advance the real/source FPS counters.
            if (dm_lifecycle_source_current(e.lifecycle_epoch, dm_front_lifecycle_epoch())) {
                // Only a real output can consume the redraw request. A
                // dropped pre-hold ticket must leave it for the idle worker.
                atomic_exchange(&g_redraw, 0);
                present_drop_last();
                g_last_present = e;
                g_last_present.physical.backing = NULL;
                if (e.native.present_backing) {
                    vk_native_present_retain(e.native.present_backing);
                    g_last_present.im=&g_last_present.native;
                }
                if (e.trace.source_ns) e.trace.work_begin_ns = mono_ns();
                present_window(e.im, e.has_crop ? e.crop : NULL, e.period, e.n, 0,
                               e.source_ns, e.docked, e.flip_y, e.replay_flags, e.lifecycle_epoch,
                               e.physical.backing ? &e.physical : NULL);
                if (e.trace.source_ns) e.trace.work_end_ns = mono_ns();
            }
            pthread_mutex_unlock(&g_present_mu);
        }
        vk_rs_variant_destroy(e.physical.backing);
        vk_rs_variant_destroy(e.native.present_backing);
        pthread_mutex_lock(&g_pq_mu);
        g_pq_tail++; g_pq_done = e.n;
        dm_present_source_end(&g_pq_source);
        if (e.trace.source_ns) e.trace.retire_ns = mono_ns();
        pthread_cond_broadcast(&g_pq_cv);
        pthread_mutex_unlock(&g_pq_mu);
        // Capture mutex never nests inside the presentation queue mutex.
#ifdef __ANDROID__
        if (dm_crash_trace_available())
            crash_trace_present(DM_TRACE_SOURCE_RETIRE,
                                e.trace.retire_ns ? e.trace.retire_ns : mono_ns(),
                                e.n, e.lifecycle_epoch, e.trace.has_image);
#endif
        if (e.trace.source_ns) vk_capture_scale_queue(e.n, e.trace);
    }
#ifdef __ANDROID__
    dm_perf_critical_thread(DM_ADPF_WORKER_PRESENT,0);
#endif
    return NULL;
}
static _Atomic int g_present_thread_started; // published by the worker startup
static void present_thread_start(void) {
    pthread_t t;
    int error=pthread_create(&t,NULL,present_thread,NULL);
    if(error){ VKLOG("[RED] presentation worker could not start (%d); using synchronous presentation",error); return; }
    atomic_store(&g_present_thread_started,1);
    pthread_detach(t);
}
static uint64_t present_enqueue(vkimg_t *im, const int crop[4], uint64_t n, double period,
                                unsigned replay_flags, const vk_reconstruction_input *physical) {   // im NULL: nothing to show, the ticket still completes in order
    // Snapshot before queue backpressure, on the source submission thread.
    // Operation mode is a notification snapshot, not shader/scene certification.
    present_queue_cv_ready();
    extern int dm_opmode(void);
    uint64_t lifecycle_epoch = dm_front_lifecycle_epoch();
    uint64_t source_ns = mono_ns();
    dm_present_queue_trace trace = {0};
    trace.has_image = im != NULL;
    if (vk_pass_dump_user_active()) {
        trace.source_ns = source_ns;
    }
#ifdef __ANDROID__
    crash_trace_present(DM_TRACE_SOURCE, source_ns, n, lifecycle_epoch, trace.has_image);
#endif
    int docked = dm_opmode() != 0, flip_y = vk_window_bottom_up();
    static int sync = -1; static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (sync < 0) sync = getenv("DM_VK_SYNC_PRESENT") != NULL;
    int front=dm_front_window()!=NULL;
    if (!sync && front) pthread_once(&once,present_thread_start);
    if (sync || !atomic_load(&g_present_thread_started)) {
        // A failed worker startup must not enqueue into an undrained FIFO.
        if (trace.source_ns) trace.synchronous = 1;
        if ((sync || front) && im) {
            pthread_mutex_lock(&g_present_mu);
            if (dm_lifecycle_source_current(lifecycle_epoch, dm_front_lifecycle_epoch())) {
                if (trace.source_ns) trace.work_begin_ns = mono_ns();
                present_window(im, crop, period, n, 0, source_ns, docked, flip_y, replay_flags, lifecycle_epoch, physical);
                if (trace.source_ns) trace.work_end_ns = mono_ns();
            }
            pthread_mutex_unlock(&g_present_mu);
        }
        if (physical) vk_rs_variant_destroy(physical->backing);
        if (im) vk_rs_variant_destroy(im->present_backing);
        pthread_mutex_lock(&g_pq_mu);
        int retired = g_pq_tail == g_pq_head;
        if (retired) {
            g_pq_done = n;
            if (trace.source_ns) trace.retire_ns = mono_ns();
            pthread_cond_broadcast(&g_pq_cv);
        }
        pthread_mutex_unlock(&g_pq_mu);   // done at once (after any queued ones)
#ifdef __ANDROID__
        if (retired && dm_crash_trace_available())
            crash_trace_present(DM_TRACE_SOURCE_RETIRE,
                                trace.retire_ns ? trace.retire_ns : mono_ns(),
                                n, lifecycle_epoch, trace.has_image);
#endif
        if (trace.source_ns) vk_capture_scale_queue(n, trace);
        return n;
    }
    if (!front && im && im->present_backing) {
        vk_rs_variant_destroy(im->present_backing);
        im=NULL;
    }
    pthread_mutex_lock(&g_pq_mu);
    while (g_pq_head - g_pq_tail >= PQ_N) pthread_cond_wait(&g_pq_cv, &g_pq_mu);   // never more than PQ_N frames behind
    // With an existing worker, even a detached/no-image ticket must
    // retire in FIFO order behind the previous source's consumers.
    typeof(g_pq[0]) *e = &g_pq[g_pq_head % PQ_N];
    e->native=(vkimg_t){0};
    e->im=front ? im : NULL;
    if (e->im && im->present_backing) {
        e->native=*im;
        e->im=NULL; // never retain a pointer into the producer's stack
    }
    e->n = n; e->period = period; e->has_crop = crop != NULL; if (crop) memcpy(e->crop, crop, sizeof e->crop);
    e->source_ns = source_ns; e->docked = docked; e->flip_y = flip_y;
    e->lifecycle_epoch = lifecycle_epoch;
    e->replay_flags = replay_flags;
    if (trace.source_ns) {
        unsigned occupied = (unsigned)(g_pq_head - g_pq_tail);
        trace.entry_ns = mono_ns();
        trace.entry_occupied = occupied + 1;
        trace.oldest_entry_age_ns = dm_present_queue_age(trace.entry_ns,
            occupied ? g_pq[g_pq_tail % PQ_N].source_ns : source_ns, occupied + 1);
    }
    e->trace = trace;
    if (physical) e->physical = *physical;
    else e->physical.backing = NULL;
    g_pq_head++; pthread_cond_broadcast(&g_pq_cv);
    pthread_mutex_unlock(&g_pq_mu);
    return n;
}
void dm_perf_frame(double period); void dm_perf_window(ANativeWindow *w, double fps); void dm_perf_frame_cost(int64_t replay_ns, int64_t gpu_ns);   // perf_android.c
void dm_perf_frame_source(double period,uint64_t ticket,uint64_t cpu_ns,int cpu_known);
#include "gfx_vk_resolution_feedback.inc"
uint64_t mtl_present(const tex_t *t, double period, const int crop[4]) {
    if (vk_replay_failure()) return 0;
    vk_init();
    uint64_t vk_replay_ns(void);
    double vk_gpu_ms_recent(void);
    static uint64_t last_exec;
    uint64_t ex=vk_replay_ns();
    int replay_cpu_known=ex>=last_exec;
    uint64_t replay_ns=replay_cpu_known?ex-last_exec:0;
    last_exec=ex;
    uint64_t active_cpu_ns;
    uint64_t rs_epoch=dm_front_lifecycle_epoch();
    int active_cpu_known=vk_replay_cpu_source_take(rs_epoch,&active_cpu_ns);
    int64_t producer_ns=dm_perf_rs_producer_cpu_ns(rs_epoch);
    double gpu_ms=vk_gpu_ms_recent();
    dm_perf_frame_cost((int64_t)replay_ns, gpu_ms > 0 ? (int64_t)(gpu_ms * 1e6) : 0);
    dm_perf_frame_source(period,g_presents+1,active_cpu_ns,active_cpu_known); // real NVN source, before asynchronous presentation
    // A longer period goes to the window only once it has held for 60 presents; a shorter one at once. Super Mario Bros. Wonder's own controller (main+0xcfd24) asks
    // for interval 2 for a frame or a few and then 1 again: each ask was a vote (176 in 3 minutes of its first level on the Y700, 27-60 a run in issue #64's log of an
    // Adreno 750 phone with a 60 Hz display), and where the display changes its mode for a vote, the switch itself lengthens the next frames (issue #45: 30-40 fps)
    // DM_VK_WINDOW_GAME_RATE=1 (live, read every 60 presents): the window asks for the game's own rate (nvn_game_fps), not the period a frame-step hold or the adaptive
    // rate lengthened. Held at 2 vsyncs for 60 presents, Breath of the Wild's window asked for 30 fps and a Galaxy S25 Ultra's display went to 30 Hz (refresh 33.3 ms);
    // every trial back to 60 then ran its first frames on that 30 Hz display, showed them late and failed within 5 presents, at 1-2 ms of GPU work a frame on its
    // title screen, and the game stayed at 30 fps for the run (the display at 30 Hz in each of four 30 fps runs, never in the runs that held 60). This line's frame
    // generation votes with its output rate instead (window_fps below), so the env only shortens the period before that vote when a player turns it on
    static int game_rate = -1; static uint64_t game_rate_at; double wperiod = period;
    if (game_rate < 0 || g_presents - game_rate_at >= 60) { const char *e = getenv("DM_VK_WINDOW_GAME_RATE"); game_rate = e && atoi(e) != 0; game_rate_at = g_presents; }
    if (game_rate) { int nvn_game_fps(void); int gf = nvn_game_fps(); if (gf > 0 && 1.0 / gf < wperiod) wperiod = 1.0 / gf; }
    // The rate asked for is the frame generation's output rate while it is on: the panel has to carry the extra images, and with the game's own rate the panel
    // stays at 60 Hz, where two images do not fit into one refresh (the FIFO swapchain carries one a refresh) — the present thread then runs at half the game's
    // rate and the game waits behind it: the game slows down
    static uint64_t rate_window_generation; static double rate_fps, want_fps; static uint64_t want_since;
    int dm_graphics_target_fps(void);
    int configured_fps = dm_graphics_target_fps();
    int unlocked = configured_fps == -1;
    double fps = unlocked ? 0.0 : window_fps(wperiod, configured_fps);
    int changed;
    if (unlocked) {
        changed = rate_fps != 0.0;
        rate_fps = want_fps = 0.0; want_since = g_presents;
    } else changed = window_rate_changed(fps, &rate_fps, &want_fps, &want_since, g_presents);
    ANativeWindow *dm_front_window_vote_ref(uint64_t *seen,int changed);
    ANativeWindow *rate_win=dm_front_window_vote_ref(&rate_window_generation,changed);
    if (rate_win) {
        if (!changed) rate_fps = fps;
        dm_perf_window(rate_win, fps);
        ANativeWindow_release(rate_win);
        atomic_store_explicit(&g_refresh_voted, 1, memory_order_relaxed);
    }
    uint64_t n = ++g_presents;
    // without display times (no VK_GOOGLE_display_timing, no window, or none came back) the hand-over time stands in, as before: the governor's late check needs readings
    { int disp = V.has_dtiming && dm_front_window() && (n <= 240 || g_pres_recorded); struct timespec ts; if (!disp) clock_gettime(CLOCK_MONOTONIC, &ts);
      present_time_begin(n, disp ? 0 : (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec); }
    vkimg_t *im = vk_tex_for_present(t);
    static uint64_t no_img, undrawn, shown;
    if (n == 600) { void crash_handlers_check(const char *when); crash_handlers_check("after 600 presents"); }
    static unsigned captured_frames;
    if (vk_pass_dump_user_active()) ++captured_frames; else captured_frames=0;
    if (n % 600 == 0) {
        const int report_window = captured_frames >= 600;
        captured_frames=0;
        extern struct { uint64_t draws, skip_prog, skip_rt, skip_pipe, passes, folded, dispatches, pipes_built, rt_kept, ns_exec, ns_desc, ns_pipe, max_pass_draws; } g_vkst; extern uint64_t g_ubd_landed, g_ubd_superseded, g_ubd_shadows, g_ubd_bytes, g_ns_submit, g_gpu_ns, g_pkg_n, g_pkg_bytes, g_pkg_ns, g_set_hits, g_set_new, g_set_key_bypass, g_ubd_racy, g_ns_set_build, g_ns_set_hash, g_ns_set_new, g_set_memo, g_set_memo_bad;
        static uint64_t psb, psh, psn, pe, pd, pp, ps, pb, pdr, pg, pkn, pkb, pkt, psm;
        if (report_window) VKLOG("replay up to present %llu: draws %llu, skipped (no program %llu, no target %llu, no pipeline %llu), passes %llu, clears folded %llu, dispatches %llu, pipelines %llu; presents shown %llu, no image %llu, never drawn %llu; uniform updates landed %llu (superseded %llu, shadows %llu, CPU reads racing a GPU write %llu), same targets kept %llu, most draws in one pass %llu",
              (unsigned long long)n, (unsigned long long)g_vkst.draws, (unsigned long long)g_vkst.skip_prog, (unsigned long long)g_vkst.skip_rt, (unsigned long long)g_vkst.skip_pipe,
              (unsigned long long)g_vkst.passes, (unsigned long long)g_vkst.folded, (unsigned long long)g_vkst.dispatches, (unsigned long long)g_vkst.pipes_built,
              (unsigned long long)shown, (unsigned long long)no_img, (unsigned long long)undrawn, (unsigned long long)g_ubd_landed, (unsigned long long)g_ubd_superseded, (unsigned long long)g_ubd_shadows, (unsigned long long)g_ubd_racy, (unsigned long long)g_vkst.rt_kept, (unsigned long long)g_vkst.max_pass_draws);
        double nd = g_vkst.draws > pdr ? (double)(g_vkst.draws - pdr) / 600 : 0;
        if (report_window) VKLOG("replay per frame (last 600): %.0f draws, replay %.2f ms (descriptor sets %.2f, pipeline keys %.2f), queue submit %.2f ms, uniform shadows %.0f KB; GPU busy %.2f ms; texture uploads %.1f (%.2f MB, %.2f ms); descriptor sets reused %llu, new %llu, key arena bypasses %llu (collecting %.2f ms, hashing %.2f, new ones %.2f), kept per stage %.0f a frame (memo differences %llu)",
              nd, (g_vkst.ns_exec - pe) / 6e8, (g_vkst.ns_desc - pd) / 6e8, (g_vkst.ns_pipe - pp) / 6e8, (g_ns_submit - ps) / 6e8, (g_ubd_bytes - pb) / 600.0 / 1024, (__atomic_load_n(&g_gpu_ns,__ATOMIC_RELAXED) - pg) / 6e8, (g_pkg_n - pkn) / 600.0, (g_pkg_bytes - pkb) / 600.0 / 1048576, (g_pkg_ns - pkt) / 6e8, (unsigned long long)g_set_hits, (unsigned long long)g_set_new, (unsigned long long)g_set_key_bypass, (g_ns_set_build - psb) / 6e8, (g_ns_set_hash - psh) / 6e8, (g_ns_set_new - psn) / 6e8,
              (g_set_memo - psm) / 600.0, (unsigned long long)g_set_memo_bad);
        { extern uint64_t g_graphics_demand_builds, g_graphics_demand_ns;
          static uint64_t builds, ns;
          if (report_window) VKLOG("graphics pipelines (last 600): %llu built on demand, %.2f ms creating",
                (unsigned long long)(g_graphics_demand_builds - builds),
                (g_graphics_demand_ns - ns) / 1e6);
          builds = g_graphics_demand_builds; ns = g_graphics_demand_ns; }
        { extern uint64_t g_compute_attempts, g_compute_failed, g_compute_compile_ns, g_compute_wait_ns;
          static uint64_t attempts, failed, compile, wait;
          if (report_window) VKLOG("compute (last 600): %llu attempted, %llu skipped, %.2f ms compiling, %.2f ms waiting for same-key prewarm",
                (unsigned long long)(g_compute_attempts - attempts), (unsigned long long)(g_compute_failed - failed),
                (g_compute_compile_ns - compile) / 1e6, (g_compute_wait_ns - wait) / 1e6);
          attempts = g_compute_attempts; failed = g_compute_failed;
          compile = g_compute_compile_ns; wait = g_compute_wait_ns; }
        { extern uint64_t g_order_kept, g_order_ended; static uint64_t pk, pn;   // gfx_vk_exec.c g_order_keep
          if (report_window && g_order_kept + g_order_ended > pk + pn) VKLOG("order-only barriers per frame (last 600): %.1f kept inside their pass, %.1f ended it", (g_order_kept - pk) / 600.0, (g_order_ended - pn) / 600.0);
          pk = g_order_kept; pn = g_order_ended; }
        void vk_replay_submit_report(uint64_t); vk_replay_submit_report(n);
        void vk_pass_report(void); vk_pass_report();
        pe = g_vkst.ns_exec; pd = g_vkst.ns_desc; pp = g_vkst.ns_pipe; ps = g_ns_submit; pb = g_ubd_bytes; pdr = g_vkst.draws; pg = __atomic_load_n(&g_gpu_ns,__ATOMIC_RELAXED); pkn = g_pkg_n; pkb = g_pkg_bytes; pkt = g_pkg_ns; psb = g_ns_set_build; psh = g_ns_set_hash; psn = g_ns_set_new; psm = g_set_memo;
    }
    // A game that crops its layer through vi (hle_vi.c) and not through its NVN window: The Legend of Zelda: Link's Awakening in handheld mode keeps a 1920x1080
    // window texture, draws into its 1280x720 corner and calls vi::SetLayerCrop 0,0 1280x720. Without the window's own crop the whole texture was shown and the picture
    // sat at its own size in one corner of the screen. The vi crop stands in only when the window has none and it lies inside the image
    int vcrop[4];
    if (im && !(crop && crop[2] > 0 && crop[3] > 0)) {
        void dm_vi_layer_crop(int c[4]); dm_vi_layer_crop(vcrop);
        if (vcrop[2] > 0 && vcrop[3] > 0 && vcrop[0] + vcrop[2] <= (int)im->w && vcrop[1] + vcrop[3] <= (int)im->h) crop = vcrop;
    }
    if (vk_pass_dump_user_active()) vk_rs_capture_replay(n, replay_ns, gpu_ms);
    { void vk_pass_dump_poll(uint64_t done, vkimg_t *present, const int crop[4], uint64_t ticket);
      uint64_t vk_fence_done(void); vk_pass_dump_poll(vk_fence_done(), im, crop, n); }
    vk_reconstruction_input physical;
    const vk_reconstruction_input *input = NULL;
    if (g_physical_offer.input.backing) {
        physical = take_physical_offer(im && im->layout == VK_IMAGE_LAYOUT_GENERAL ? im : NULL, n);
        if (physical.backing) input = &physical;
    }
    vk_replay_work_cpu_boundary(n,replay_ns,replay_cpu_known,active_cpu_ns,active_cpu_known);
    vk_guest_flow_source_trim(n);
    if(vk_pass_dump_user_active())
        VKLOG("[perf] REPLAY_CPU source=%llu elapsed_ns=%llu active_ns=%llu active_known=%d",
            (unsigned long long)n,(unsigned long long)replay_ns,
            (unsigned long long)active_cpu_ns,active_cpu_known);
    if (!im) { no_img++; return present_enqueue(NULL, NULL, n, period, 0, NULL); }
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) { undrawn++; return present_enqueue(NULL, NULL, n, period, 0, NULL); }   // never drawn into: nothing to show yet
    shown++;
    if (shot_wanted(n)) shot(im, n);
    // Replay owns the wrapper here. Adopt the exact allocation and copy
    // presentation metadata before cache sweep or queue backpressure.
    vk_rs_variant *lease=vk_present_backing_acquire(im);
    if (!lease) {
        static uint64_t rejected;
        uint64_t count=++rejected;
        if (count<=4 || !(count&(count-1))) VKLOG("[RED] native present backing unavailable (%llu)",(unsigned long long)count);
        return present_enqueue(NULL,NULL,n,period,0,input);
    }
    vkimg_t snapshot=vk_native_present_snapshot(im,lease);
    unsigned replay_flags = vk_guest_reconstruction_flags();
    { void vk_pass_frame(void); vk_pass_frame(); void vk_tex_sweep(void); vk_tex_sweep(); }
    if (n % 1800 == 0) {   // every ~30 s: the pipeline cache to disk on a thread of its own (an Android app can be killed without any exit path)
        void vk_pipeline_cache_save(void); pthread_t th; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_create(&th, &a, (void *(*)(void *))(void *)vk_pipeline_cache_save, NULL); pthread_attr_destroy(&a);
    }
    uint64_t ticket=present_enqueue(&snapshot, crop, n, period, replay_flags, input);
    rs_source_feedback(n,rs_epoch,active_cpu_known?active_cpu_ns:0,producer_ns);
    vk_rs_publish_source_frame(n);
    rs_source_recorded(n);
    return ticket;
}
// OpenGL ES games (gl_android.c): their frames are AHardwareBuffers the device's GL driver drew, imported as images and shown as an NVN window texture is
vkimg_t *vk_image_from_ahb(AHardwareBuffer *ahb, uint32_t w, uint32_t h) {
    vk_init();
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    if (vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, ahb, &ap)) { VKRED_ONCE(92, "vkGetAndroidHardwareBufferPropertiesANDROID failed for a GL frame buffer"); return NULL; }
    VkExternalMemoryImageCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    vkimg_t *im = calloc(1, sizeof *im);
    if (vkCreateImage(V.dev, &ci, NULL, &im->img)) { VKRED_ONCE(93, "vkCreateImage for a GL frame buffer failed"); free(im); return NULL; }
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, NULL, ahb};
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &imp, im->img, VK_NULL_HANDLE};
    uint32_t mt = 0; while (mt < 32 && !(ap.memoryTypeBits & (1u << mt))) mt++;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ded, ap.allocationSize, mt};
    if (vkAllocateMemory(V.dev, &ai, NULL, &im->mem) || vkBindImageMemory(V.dev, im->img, im->mem, 0)) { VKRED_ONCE(94, "importing a GL frame buffer into Vulkan failed");
        if (im->mem) vkFreeMemory(V.dev, im->mem, NULL); vkDestroyImage(V.dev, im->img, NULL); free(im); return NULL; }   // (tried again at the next frame: nothing of this one stays)
    im->fmt = VK_FORMAT_R8G8B8A8_UNORM; im->w = w; im->h = h; im->d = im->layers = im->levels = im->samples = 1; im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKLOG("GL frame buffer %ux%u imported (memory type %u, %llu bytes)", w, h, mt, (unsigned long long)ap.allocationSize);
    return im;
}
uint64_t vk_present_vkimg(vkimg_t *im, double period) {
    vk_init();
    dm_perf_frame_cost(0,0); // external GL must not inherit an NVN GPU estimate
    dm_perf_frame(period);
    uint64_t n = ++g_presents;
    { int disp = V.has_dtiming && dm_front_window() && (n <= 240 || g_pres_recorded); struct timespec ts; if (!disp) clock_gettime(CLOCK_MONOTONIC, &ts);
      present_time_begin(n, disp ? 0 : (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec); }
    uint64_t unused_cpu;
    (void)vk_replay_cpu_source_take(dm_front_lifecycle_epoch(),&unused_cpu);
    vk_replay_work_boundary(n,0); // external GL has no NVN replay timing
    if (shot_wanted(n) && im->layout == VK_IMAGE_LAYOUT_GENERAL) shot(im, n);
    return present_enqueue(im, NULL, n, period, 0, NULL);
}
static void present_wait_ticket(uint64_t tk,int source_only) {
    if (!tk) return;
    present_queue_cv_ready();
    pthread_mutex_lock(&g_pq_mu);
    struct timespec dl; clock_gettime(CLOCK_MONOTONIC, &dl); dl.tv_sec += 1;
    while (!dm_present_source_ready(&g_pq_source,tk,g_pq_done,source_only)) {
        int rc = pthread_cond_timedwait(&g_pq_cv, &g_pq_mu, &dl);
        if (rc == ETIMEDOUT) {
            if (dm_present_source_ready(&g_pq_source,tk,g_pq_done,source_only)) break;
            VKLOG("[perf] presentation retirement wait: target=%llu completed=%llu occupancy=%llu",
                (unsigned long long)tk, (unsigned long long)g_pq_done,
                (unsigned long long)(g_pq_head-g_pq_tail));
            clock_gettime(CLOCK_MONOTONIC, &dl); ++dl.tv_sec;
        } else if (rc) die("[vk] presentation retirement wait failed");
    }
    pthread_mutex_unlock(&g_pq_mu);
}
// Finalization and external clients still wait for the complete WSI job.
void mtl_present_wait(uint64_t tk) { present_wait_ticket(tk,0); }
// NVN acquire only: same-queue source ordering, not scanout or resource
// retirement. Synchronous and non-native jobs use full retirement.
void vk_present_source_wait(uint64_t tk) { present_wait_ticket(tk,1); }
double mtl_presented_time(uint64_t n) { return present_time_get(n); }
double vk_refresh_ms(void) { return V.has_dtiming && atomic_load(&g_pres_recorded) ? atomic_load(&g_refresh_published) / 1e6 : 0; }   // perf_android.c's late check: the display's refresh, when display times are what it gets
uint64_t vk_refresh_cycle_ns(void) { return atomic_load(&g_refresh_published); }   // dm_framegen.c: the refresh cap (how many presented images fit a game frame)
uint32_t mtl_present_qos(void) { return 0; }
int mtl_link_active(void) { return 0; }
int mtl_link_wait_tick(int vsyncs, uint64_t timeout_ns) { (void)vsyncs; (void)timeout_ns; return 0; }
int mtl_has_window(void) { return dm_front_window() != NULL; }
int mtl_display_hz(void) { return 60; }
int mtl_fps_target(void) { return DM_GAME_FPS_TARGET > 0 ? DM_GAME_FPS_TARGET : 60; }
// The adaptive frame rate's ceiling (perf_android.c fps_cap_step): the profile's fps_ceiling (30, or 0 for none; Cardfight!! Vanguard Dear Days 2 and Pokémon Mystery Dungeon Rescue Team DX set it), which
// DM_FPS_CEILING overrides (porter's --fps60 writes 0). A game whose host frame step is on (the rewriter's state page, loader.c dm_fps_state) gets none whatever the key says:
// its holds are the frame step's (Breath of the Wild's VFR override fixes its step at one vsync, which a 30 fps ceiling would run at half speed)
extern uint8_t *dm_fps_state;
int dm_fps_ceiling(void) {
    static int c = -1;
    if (c < 0) { const char *e = getenv("DM_FPS_CEILING"); c = e ? atoi(e) : DM_GAME_FPS_CEILING; if (c != 30 || dm_fps_state) c = 0; }
    return c;
}
void mtl_xv_window_tex(uint64_t serial) { (void)serial; }
void mtl_prog_release(prog_t *p) { (void)p; }
