// Android port, Vulkan backend: the command replay (mtl_exec, see gfx_vk.h and nvn_obj.h's record format).
// State records update a shadow of the NVN state; a draw or dispatch turns it into a pipeline (cached by everything that shapes it), descriptor sets (one per
// stage, filled from the shader's reflection: uniform slots, the shader's c1, the driver's c0 / c2 segments, textures and samplers by handle, images, storage
// buffers) and the draw. Render passes open lazily at the first draw or clear after SetRenderTargets and close before anything that is not drawing.
// Version 1 orders everything with whole-pipeline barriers around passes, copies and dispatches.
#include "gfx_vk.h"
#include "gfx_vk_spv_position.h"
#include "gfx_vk_format_properties.h"
#include "gfx_vk_replay_config.h"
#include "gfx_vk_view_ranges.h"
#include "gfx_vk_view_usage.h"
#include "spatial_upscaler.h"
#include "gfx_vk_slot.h"
#include "gfx_vk_pool_handle.h"
#include "gfx_vk_gsr2.h"
#include "gfx_vk_reconstruction_limits.h"
#include "gfx_vk_flow_budget.h"
#include "gfx_vk_flow_feedback.h"
#include "gfx_vk_guest_flow_cost.h"
#include "gfx_vk_easu_policy.h"
#include "gfx_vk_easu_headroom.h"
#include "gfx_vk_readback_span.h"
#include "gfx_vk_linear_span.h"
#include "gfx_vk_transfer_bounds.h"
#include "gfx_vk_graphics_history.h"
#include "gfx_vk_history_index.h"
#include "gfx_vk_pipeline_claim.h"
#include "gfx_vk_prewarm_admission.h"
#include "gfx_vk_replay_cpu.h"
#include "gfx_vk_set_cache.h"
#include "gfx_vk_passdump_plan.h"
#include "gfx_vk_shadow_depth_policy.h"
#include "gfx_vk_color_read_policy.h"
#include "gfx_vk_resolution_plan.h"
#include "gfx_vk_resolution_raster.h"
#include "gfx_vk_resolution_ownership.h"
#include "gfx_vk_resolution_support.h"
#include "gfx_vk_resolution_compute.h"
#include "gfx_vk_resolution_frame.h"
#include "gfx_vk_resolution_live.h"
#include "gfx_vk_resolution_compute_proof.h"
#include "gfx_vk_resolution_pointwise.h"
#include "gfx_vk_resolution_preflight.h"
#include "nvn_hmap.h"
#include "nvn_dynres_policy.h"
#include "game_profile.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>

VkPipelineLayout vk_pipeline_layout(VkDescriptorSetLayout sets[5], int nsets);
void vk_shader_c1(vkshader_t *s, VkBuffer *buf, VkDeviceSize *off, VkDeviceSize *len);
VkBufferView vk_tbuf_view(const tex_t *t, int storage);
void vk_sub_update(uint64_t dst, const void *data, uint64_t n);
int prog_key(const prog_t *p, unsigned st, uint8_t key[8]);

// ---------------- NVN state shadow ----------------
static struct {
    const prog_t *prog; vkshader_t *sh[6]; int prog_ok;
    p_bind_buf ubo[6][16], ssbo[6][16];
    uint64_t tex[6][256], samp[6][128], img[6][32], tex_sseq[6][256], samp_sseq[6][128];   // *_sseq: the sampler registrations made before the bind (gfx_vk_tex.c vk_samp_at)
    // The executing pools, not the recorder's pools, own the local handle namespace.
    // Keep resolved host IDs for the descriptor collector and resolution proofs.
    uint32_t raw_tex[6][256], raw_samp[6][128], raw_img[6][32];
    int pool_tex_base, pool_samp_base;
    blend_st blend[8]; color_st color; chmask_st chmask; ms_st ms; poly_st poly; ds_st ds;
    uint32_t vattr[16]; vs_st vstream[16]; NVNbufferRange vbuf[16];
    float vp[16][4]; float dnear, dfar; p_scissor sc; int sc_set; uint8_t vp_sw[16][4];   // vp_sw: viewport swizzles XOR the identity (p_vp_swizzle)
    int sref[2], smask[2], swmask[2];
    p_depth_bounds bounds;
    p_poly_offset pofs; float blendc[4]; int depth_clamp, rast_discard, prim_restart;
    tex_t rt_col[8], rt_dep; view_t rt_cview[8], rt_dview; uint8_t rt_has_col[8], rt_has_cview[8], rt_has_dep, rt_has_dview; int rt_n; uint32_t rt_bad[8];   // rt_bad: the first word of a colour slot that is not a texture object (traces)
    int64_t row_stride, image_stride;
    // the open render pass
    int pass_open; uint32_t pass_w, pass_h; VkFormat cfmt[8], dfmt; VkImageAspectFlags daspect; uint32_t samples; int ncol;
    VkPipeline bound_pipe; int rp_pass;   // rp_pass: the open pass began with vkCmdBeginRenderPass
} S;
// Shared by replay and speculative resolution-scope lookahead. The latter
// updates only its private copy, without modifying replay memo generations.
static int pool_rebase_state(__typeof__(S) *s, int tex, int base) {
    int *selected = tex ? &s->pool_tex_base : &s->pool_samp_base;
    if (*selected == base) return 0;
    *selected = base;
    for (unsigned st=0; st<6; ++st) {
        vk_pool_rebase_slots(s->raw_tex[st],s->tex[st],256,s->pool_tex_base,s->pool_samp_base);
        if (tex) vk_pool_rebase_slots(s->raw_img[st],s->img[st],32,s->pool_tex_base,0);
        else vk_pool_rebase_slots(s->raw_samp[st],s->samp[st],128,0,s->pool_samp_base);
    }
    return 1;
}
static p_tf_bind g_tf[4]; static uint64_t g_tf_off[4]; static int g_tf_on, g_tf_in_pass; static uint32_t g_tf_verts;   // transform feedback: buffers, bytes written into each, capture on, a capture in the open pass (xfb_begin), vertices captured since Begin
static int g_depth_zero = 1, g_lower_left;
void mtl_set_depth_zero(int on) { g_depth_zero = on; }
void mtl_set_origin_lower_left(int on) { g_lower_left = on; }
// NVN's upper-left mode has clip space y up (as Metal and D3D): it is drawn with a flipped viewport over the same top-left rectangle, lower-left mode without
// one; the scissor is then never flipped and the winding follows nvn_mtl.m's. Drawn the other way, every blit flipped the picture (NEO docked: upside down)
// and the winding had to be inverted. DM_VK_FLIPY=0 brings the old way back
#include <dlfcn.h>
static int g_flipy;
// Lower-left mode then stores the window image bottom-up (GL's rows), so the present flips it as nvn_mtl.m does (Celeste's MonoGame keeps NVN's default lower-left origin)
int vk_window_bottom_up(void) { return g_lower_left && g_flipy; }
static void state_reset(void) {
    memset(&S, 0, sizeof S);
    S.dnear = 0; S.dfar = 1;
    S.chmask.mask = 0xffffffffu;
    S.color.logic_op = 3;
    S.poly.front = 1; S.poly.mode = 2;
    S.ds.dw = 1; S.ds.df = 2; S.ds.sf_f = S.ds.sf_b = 8; S.ds.fail_f = S.ds.zfail_f = S.ds.zpass_f = S.ds.fail_b = S.ds.zfail_b = S.ds.zpass_b = 1;
    S.smask[0] = S.smask[1] = S.swmask[0] = S.swmask[1] = 0xff;
    for (int i = 0; i < 8; i++) { S.blend[i].target = i; S.blend[i].src_rgb = S.blend[i].src_a = 2; S.blend[i].dst_rgb = S.blend[i].dst_a = 1; S.blend[i].eq_rgb = S.blend[i].eq_a = 1; }
}
static void prewarm_start(void); static void compute_warm_start(void); static void build_dump(void);
static void compute_fault_init(void);
static vk_prewarm_admission g_prewarm_admission=VK_PREWARM_ADMISSION_INIT;
extern uint64_t dm_front_lifecycle_epoch(void);
static uint64_t g_set_epoch = 1;   // the submission the descriptor set cache belongs to (stage_set)
static int32_t g_pass_bb[4];   // bounding box of the scissors the open pass's draws used (x0 y0 x1 y1)
static int g_cb_draws;   // draws in the command buffer being recorded (vk_cmd_split after DM_VK_CB_DRAWS draws, 0 = never)
static int g_psplit, g_psplit_depth, g_psplit_now, g_ord_parts, g_setsplit;   // DM_VK_PASS_SPLIT / _DEPTH (prepare_draw); g_psplit_now: the pass being begun goes on with the one just ended (begin_pass cuts before it);
                                                                    // g_ord_parts: ordinary DM_VK_CB_DRAWS cuts in this submission, kept to the old 15 (MAIN_CBS was 16): the extra parts are for pass splits
static int g_var_now;   // the bisection's change for the draw being recorded (see g_bis_var)
static int g_tracing;   // the draw being recorded is the one the bisection found (its descriptors are logged)
// replay counters, printed by gfx_vk_present.c every 600 presents (draws done and skipped by reason, passes, clears folded into load ops, dispatches)
struct { uint64_t draws, skip_prog, skip_rt, skip_pipe, passes, folded, dispatches, pipes_built, rt_kept, ns_exec, ns_desc, ns_pipe, max_pass_draws; } g_vkst;
static uint64_t g_pass_light, g_pd_light_done;
static uint64_t g_pass_draws, g_pass_blended_draws;   // ns_*: time in the replay, its descriptor sets, its pipeline keys and lookups
static inline uint64_t tnow(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void vk_pipeline_prewarm_source(uint64_t ticket,uint64_t epoch,int stressed) {
    vk_prewarm_source(&g_prewarm_admission,ticket,epoch,tnow(),stressed);
    if (ticket && ticket%600==0) {
        vk_prewarm_window w=vk_prewarm_take_window(&g_prewarm_admission);
        if (w.admitted || w.active || w.demand || w.quiet || w.stale)
            VKLOG("PREWARM_ADMISSION source=%llu admitted=%llu active=%llu demand=%llu quiet=%llu stale=%llu",
                (unsigned long long)ticket,(unsigned long long)w.admitted,
                (unsigned long long)w.active,(unsigned long long)w.demand,
                (unsigned long long)w.quiet,(unsigned long long)w.stale);
    }
}
static void prewarm_wait(void) {
    // Only speculative workers use this path; no pipeline/queue lock is held.
    while(!vk_prewarm_try(&g_prewarm_admission,tnow(),dm_front_lifecycle_epoch())) {
        const struct timespec delay={0,20000000};
        nanosleep(&delay,NULL);
    }
}
// The per-draw timers (about 10 a draw, ~3,000 draws a frame): the arm64 counter register read directly, a few ns against clock_gettime's ~20-40, in ns
static inline uint64_t tick(void) {
#if defined(__aarch64__)
    static uint64_t q; if (!q) { uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); q = (1000000000ull << 32) / f; }
    uint64_t c; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(c)); return (uint64_t)(((unsigned __int128)c * q) >> 32);
#else
    return tnow();
#endif
}
// Measurement switches, read again at every submission so DM_CTL "env" lines change them while the game runs (never for normal play: they draw wrong):
// DM_VK_X_NOBAR=1 no barrier before a pass, DM_VK_X_DEPTH=1 depth neither loaded nor stored, DM_VK_X_COLOR=1 colour not loaded unless cleared
static int g_x_nobar, g_x_depth, g_x_color, g_x_cbdraws, g_x_taildraws, g_x_tracepass = -1, g_sub_pass;   // DM_VK_TRACE_PASS=n: log every draw of the submission's pass n (once)
static int g_x_listpasses;
uint64_t vk_replay_ns(void) { return g_vkst.ns_exec; }   // the replay time so far (gfx_vk_present.c: a frame's cost for the adaptive rate)
// flicker experiments (DM_CTL env lines, read every submission): DM_VK_X_NOSETC no descriptor set reuse, DM_VK_X_NODRVC no driver segment reuse, DM_VK_X_LANDCUT deferred
// uniform updates land at each cut, DM_VK_X_NOKEEP no pass kept for the same targets, DM_VK_X_NOSHC no shadow reuse
int g_ubd_heap = 1;   // DM_VK_UBD_HEAP=0 (live): a deferred uniform update keeps no copy in ordinary memory, and the shadows read it back from scratch, as before (gfx_vk_core.c vk_sub_update)
int g_pool_slots = 1;   // DM_VK_POOL_SLOTS=0 (live): gfx_vk_core.c vk_pool_of looks in the last four pools it found alone, without its 512 page slots (as before them)
int g_x_inflkeep;   // DM_VK_UBD_KEEP=1 (live): every landed uniform update stays listed until its submission completes, as before (gfx_vk_core.c vk_ubd_land), for A/B runs
static int g_fdz = 1;  // DM_VK_FDZ (live): fragment-depth variants for draws on depth written by fragment shaders (pipeline key fdz)
enum { LRZ_READ = 2, LRZ_SWITCH = 4, LRZ_CUT = 8, LRZ_ALL = 14, LRZ_CUT_RD = 16, LRZ_CORNER = 32 };   /* LRZ_CUT_RD: only read at a cut; LRZ_CORNER: the last texel, not the first (tests) */   // DM_VK_LRZ_TOUCH bits: the read before a load pass, the write-back on a depth switch, the write-back at a cut
static int g_vb_coalesce = 1, g_cache_probe;
static int g_x_nosetc, g_x_nodrvc, g_x_landcut, g_x_nokeep, g_x_nobc, g_x_cutany, g_lrz_touch, g_xfb_on = 1, g_x_nogs, g_spv_alt, g_x_nodispbar; int g_x_noshc;   // g_xfb_on: DM_VK_XFB=0 captures no transform feedback (A/B)
static int g_x_nosetmemo, g_x_setverify;   // DM_VK_X_NOSETMEMO=1 (live, A/B): no per-stage set memo; DM_VK_X_SETVERIFY=1 (live): one memo hit in 64 checked (see stage_set)
static int g_vbound = 1;   // DM_VK_VBOUND (see vbuf_bound)
// DM_VK_PROF_SLOW=1 (live): a submission whose replay took over 40 ms logs where it went: pipelines built on the replay thread, textures (vk_tex: images made and
// packaged uploads, the latter also apart), the copied pools' sync before it, shader modules, and the rest
int g_prof_on; uint64_t g_prof_ns[8]; static uint64_t g_prof_t0, g_prof_pkg0, g_prof_npkg0, g_prof_pipes0;
static int g_async_pipe = 1;   // DM_VK_ASYNC_PIPE (see async_pipe)
static int g_minimal_back;
static int g_lin_back = 1;   // DM_VK_LIN_BACK (see lin_back)
static int g_samp_snap = 1;   // DM_NVN_SAMP_SNAP=0 (live): samplers as registered now, not as the bind saw them (gfx_vk_tex.c vk_samp_at)
static uint64_t g_x_flat[8]; static int g_x_flat_mode[8], g_x_nflat;   // DM_VK_X_FLAT_VS=<vertex shader key>[:mode][,...] (debugging; pipelines made after it is set): mode bits 1 solid magenta pixel shader, 2 no depth test, 4 no blending (7 when left out)
static uint32_t vertex_debug_mode(uint64_t key) {
    for (int i=g_x_nflat-1;i>=0;i--) if (key==g_x_flat[i]) return (uint32_t)g_x_flat_mode[i];
    return 0;
}
// Additional diagnostic bits: 8 no alpha coverage, 16 no depth bias, 32 no depth test/write, 64 no stencil. The mode is part of the pipeline key so live changes take effect.
static uint64_t g_x_logfs;   // DM_VK_LOG_FS=<fragment shader key> (live): one line per draw with it, with its samplers as the draw sees them
static int g_rd_touch = 1, g_x_rdkeep, g_x_nskipvs; static uint64_t g_x_skipvs[8];   // DM_VK_RD_TOUCH, DM_VK_X_RDKEEP, DM_VK_X_SKIPVS (see prepare_draw)
static char g_x_tracesize[40], g_x_traceframe[40]; static int g_x_traceframe_on;
// DM_VK_WATCH=<pool offset, hex>[#n] (live): log the next n (20) uses of images at that offset of their pool (attachment, sampled, copy), with the pass and present
// numbers, to find what fills a texture a pass reads
static long long g_watch_off = -1; static int g_watch_n; extern uint64_t g_tex_frame;
// DM_VK_UBO_LOG=<shader key, hex>[#n] (live): log the next n (40) uniform buffers that shader reads (present, stage, register, address, a hash and the first 16 words)
static uint64_t g_ubolog_key; static int g_ubolog_n;
static void ubo_log(const vkshader_t *s, int st, int reg, uint64_t a, uint64_t n) {
    if (!g_ubolog_key || s->key != g_ubolog_key || g_ubolog_n <= 0) return;
    g_ubolog_n--; uint8_t buf[4096]; if (n > sizeof buf) n = sizeof buf; void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst); vk_ubd_read(a, n, buf);
    uint64_t h = 1469598103934665603ull; for (uint64_t i = 0; i < n; i++) h = (h ^ buf[i]) * 1099511628211ull; float f[16] = {0}; memcpy(f, buf, n < 64 ? n : 64);
    // every word of 512 bytes, as floats: from byte 0, or from DM_VK_UBO_LOG_FROM=<byte offset> (live, a multiple of 16) for fields further in
    const char *fe = getenv("DM_VK_UBO_LOG_FROM"); uint32_t from = fe ? (uint32_t)atoi(fe) & ~15u : 0; if (from >= n) from = 0;
    char t[4096]; int k = from ? snprintf(t, sizeof t, "(from +%u) ", from) : 0; uint32_t nw = (uint32_t)(n - from < 512 ? n - from : 512) / 4; (void)f;
    for (uint32_t i = 0; i < nw && k < (int)sizeof t - 24; i++) { float v; memcpy(&v, buf + from + 4 * i, 4); k += snprintf(t + k, sizeof t - k, "%s%g", i ? (i % 4 ? " " : " | ") : "", v); }
    if (st == 0 && reg == 0 && S.vbuf[0].address) {   // the vertex stream 0 the draw reads, hashed the same way (CPU view at replay)
        uint64_t vn = S.vbuf[0].size > sizeof buf ? sizeof buf : S.vbuf[0].size, vh = 1469598103934665603ull; memcpy(buf, (const void *)(uintptr_t)S.vbuf[0].address, vn);
        for (uint64_t i = 0; i < vn; i++) vh = (vh ^ buf[i]) * 1099511628211ull;
        float v[6] = {0}; memcpy(v, buf, vn < 24 ? vn : 24);
        if (S.rt_has_dep) VKLOG("ubo: present %llu pass %d depth target pool %#llx+%#llx serial %llu; depth test %d func %d", (unsigned long long)g_tex_frame, g_sub_pass - 1,
                                (unsigned long long)(uintptr_t)S.rt_dep.pool, (unsigned long long)S.rt_dep.off, (unsigned long long)S.rt_dep.serial, S.ds.dt, S.ds.df);
        VKLOG("ubo: present %llu vertex stream 0 %#llx +%llu hash %016llx: %g %g %g %g %g %g", (unsigned long long)g_tex_frame, (unsigned long long)S.vbuf[0].address, (unsigned long long)S.vbuf[0].size,
              (unsigned long long)vh, v[0], v[1], v[2], v[3], v[4], v[5]);
        void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst); vk_ubd_read(a, n, buf); }
    VKLOG("ubo: present %llu pass %d stage %d c%d %#llx +%llu hash %016llx: %s", (unsigned long long)g_tex_frame, g_sub_pass - 1, st, reg, (unsigned long long)a, (unsigned long long)n, (unsigned long long)h, t);
}
// DM_VK_TEXDUMP=<pool hex>+<offset hex> (read when a pass dump starts; the trace prints both): during the dump, the first sampled image there is blitted (level 0, up to 6 layers)
// into RGBA16F images and dumped with the passes, so a compressed texture (BC6H cube maps...) can be looked at decoded by the GPU
static long long g_td_off = -1; static unsigned long long g_td_pool; static vkimg_t *g_td_im; static int g_td_done;
void vk_texdump_note(vkimg_t *im) { if (g_td_off >= 0 && !g_td_done && !g_td_im && im && im->off == g_td_off && im->pool == g_td_pool) g_td_im = im; }
// the pass list (DM_VK_TRACE_PASS=-2, DM_VK_LIST_AT): the images each pass or dispatch reads, by pool offset, printed at its end
static uint64_t g_lst_rd[48]; static int g_lst_nrd;
// the images each stage's set was last collected with (prepare_draw: a memoized set keeps its last collection's), for the order barrier check below
typedef struct { uint64_t pool; int64_t off, size; } stimg_t;
static stimg_t g_stimg[3][32]; static int g_stn[3], g_coll_st = -1;
// Order-only barriers inside a pass (profile key order_keep; DM_VK_ORDER_KEEP=0/1, live, overrides it). Every barrier ends the pass (OP_BARRIER), and on a tiled GPU each
// pass begun again on the same attachments stores and loads all of them: Monster Hunter Rise orders its fragments (NVN barrier 0x2, sometimes 0x1) between almost every
// draw of its decal, transparent and effect passes on the 960x540 scene (B10G11R11 + R8 + D24S8), 98 of its 182 passes a frame begun again that way. With the key a barrier
// of only ORDER_PRIMITIVES / ORDER_FRAGMENTS / ORDER_FRAGMENTS_TILED leaves the pass open and is decided at the next draw (prepare_draw): the pass ends there, with the
// barrier, when that draw samples one of the pass's attachments, or a shader of it or of an earlier draw of the pass writes memory (shader_wmem). Attachment writes
// themselves keep their order inside a pass (primitive order). Off by default: Xenoblade Chronicles 3's characters tore with such barriers kept
static int g_order_keep, g_order_pending, g_order_check, g_pass_wmem; uint64_t g_order_kept, g_order_ended;   // (kept / ended: gfx_vk_present.c reports them)
static void list_reads(const char *what) {
    if (!g_lst_nrd) return;
    char t[1024]; int k = 0; for (int i = 0; i < g_lst_nrd && k < (int)sizeof t - 24; i++) k += snprintf(t + k, sizeof t - k, " %llx", (unsigned long long)g_lst_rd[i]);
    VKLOG("    %s reads%s", what, t); g_lst_nrd = 0;
}
void vk_watch(const vkimg_t *im, const char *what) {
    if (g_x_listpasses && im && what[0] == 's') { uint64_t o = (uint64_t)im->off; int i = 0; while (i < g_lst_nrd && g_lst_rd[i] != o) i++; if (i == g_lst_nrd && i < 48) g_lst_rd[g_lst_nrd++] = o; }
    if (g_coll_st >= 0 && im && what[0] == 's') { if (g_stn[g_coll_st] < 32) g_stimg[g_coll_st][g_stn[g_coll_st]++] = (stimg_t){im->pool, im->off, im->size}; else g_stn[g_coll_st] = 33; }   // 33: too many to keep
    if (g_watch_off < 0 || !im || im->off != g_watch_off || g_watch_n <= 0) return;
    g_watch_n--; VKLOG("watch: present %llu pass %d (%ux%u): %s %ux%u fmt %d pool %#llx+%#llx (image %p, nvn flags %#x, %d overlapping)", (unsigned long long)g_tex_frame, g_sub_pass - 1, S.pass_w, S.pass_h, what, im->w, im->h, im->fmt,
                       (unsigned long long)im->pool, (unsigned long long)im->off, (const void *)im, im->flags, im->novl);
}
static void cpu_ready_config(void) {
    const char *e = getenv("DM_VK_CPU_READY");
    g_vk_cpu_ready = !(e && !atoi(e));   // live A/B: =0 leaves CPU reads unsynchronized
}
static _Atomic uint64_t g_x_config_epoch;
static vk_replay_config_refresh g_x_config_refresh;
static int g_prof_env;
static uint64_t g_config_ns, g_config_reads, g_config_submissions;

void vk_replay_config_changed(void) {
    atomic_fetch_add_explicit(&g_x_config_epoch, 1, memory_order_release);
}

static void x_read_options(void) { cpu_ready_config(); const char *c = getenv("DM_VK_CB_DRAWS"); g_x_cbdraws = c ? atoi(c) : 128;
    g_x_taildraws=vk_replay_tail_draws(g_x_cbdraws,V.driver_id==VK_DRIVER_ID_MESA_RADV,
        V.props.vendorID,getenv("DM_VK_RADV_TAIL_BATCH"));
    const char *fy = getenv("DM_VK_FLIPY"); g_flipy = !(fy && !atoi(fy));   // on unless DM_VK_FLIPY=0
    const char *e;
    g_order_keep = (e = getenv("DM_VK_ORDER_KEEP")) ? atoi(e) != 0 : DM_GAME_ORDER_KEEP;
    g_prof_env = (e = getenv("DM_VK_PROF")) && atoi(e);
    g_x_nobar = (e = getenv("DM_VK_X_NOBAR")) && atoi(e); g_x_depth = (e = getenv("DM_VK_X_DEPTH")) && atoi(e); g_x_color = (e = getenv("DM_VK_X_COLOR")) && atoi(e);
    g_x_nosetc = (e = getenv("DM_VK_X_NOSETC")) && atoi(e); g_x_nodrvc = (e = getenv("DM_VK_X_NODRVC")) && atoi(e); g_x_landcut = (e = getenv("DM_VK_X_LANDCUT")) && atoi(e);
    g_x_nodispbar = (e = getenv("DM_VK_X_NODISPBAR")) && atoi(e);
    g_minimal_back = (e = getenv("DM_VK_MINIMAL_BACK")) && atoi(e);
    g_cache_probe = V.driver_id==VK_DRIVER_ID_MESA_RADV && V.pipeline_cache_control && V.pcache &&
        (!(e=getenv("DM_VK_RADV_CACHE_PROBE")) || atoi(e));
    g_vb_coalesce = !(e = getenv("DM_VK_VB_COALESCE")) || atoi(e);
    g_x_nokeep = (e = getenv("DM_VK_X_NOKEEP")) && atoi(e); g_x_nobc = (e = getenv("DM_VK_X_NOBC")) && atoi(e); g_x_noshc = (e = getenv("DM_VK_X_NOSHC")) && atoi(e); g_x_cutany = (e = getenv("DM_VK_X_CUTANY")) && atoi(e); g_x_nogs = (e = getenv("DM_VK_X_NOGS")) && atoi(e); g_spv_alt = (e = getenv("DM_VK_SPV_ALT")) && atoi(e); g_rd_touch = !((e = getenv("DM_VK_RD_TOUCH")) && !atoi(e));
    g_lrz_touch = (e = getenv("DM_VK_LRZ_TOUCH")) ? atoi(e) : (V.driver_id == VK_DRIVER_ID_MESA_RADV ? 0 : 1); if (g_lrz_touch == 1) g_lrz_touch = LRZ_ALL;   /* 0 none, 1 all, else LRZ_* bits */ g_fdz = !((e = getenv("DM_VK_FDZ")) && !atoi(e)); g_xfb_on = !((e = getenv("DM_VK_XFB")) && !atoi(e));
    g_psplit = (e = getenv("DM_VK_PASS_SPLIT")) ? atoi(e) : 0; g_setsplit = (e = getenv("DM_VK_SETSPLIT")) && atoi(e); g_x_inflkeep = (e = getenv("DM_VK_UBD_KEEP")) && atoi(e); g_ubd_heap = !((e = getenv("DM_VK_UBD_HEAP")) && !atoi(e)); g_pool_slots = !((e = getenv("DM_VK_POOL_SLOTS")) && !atoi(e)); g_psplit_depth = (e = getenv("DM_VK_PASS_SPLIT_DEPTH")) && atoi(e);
    g_x_rdkeep = (e = getenv("DM_VK_X_RDKEEP")) && atoi(e); g_vbound = !((e = getenv("DM_VK_VBOUND")) && !atoi(e)); g_x_logfs = (e = getenv("DM_VK_LOG_FS")) ? strtoull(e, NULL, 16) : 0; g_x_nflat = 0; if ((e = getenv("DM_VK_X_FLAT_VS"))) for (char *q = (char *)e; *q && g_x_nflat < 8; ) { char *nx; uint64_t v = strtoull(q, &nx, 16); if (nx == q) break; int m = 7; if (*nx == ':') m = (int)strtol(nx + 1, &nx, 10); g_x_flat_mode[g_x_nflat] = m; g_x_flat[g_x_nflat++] = v; q = *nx ? nx + 1 : nx; } g_samp_snap = !((e = getenv("DM_NVN_SAMP_SNAP")) && !atoi(e)); g_lin_back = !((e = getenv("DM_VK_LIN_BACK")) && !atoi(e)); g_async_pipe = !((e = getenv("DM_VK_ASYNC_PIPE")) && !atoi(e)); g_prof_on = (e = getenv("DM_VK_PROF_SLOW")) && atoi(e); { extern volatile int g_vk_samp_log, g_vk_samp_log_boot; static int first = 1;   // the first read sees the start-up value, which mtl_reg_samp (game threads, no setenv there) may have taken already: not armed twice
      if ((e = getenv("DM_VK_SAMP_LOG")) && atoi(e) > 0) { if (!(first && atoi(e) == g_vk_samp_log_boot)) g_vk_samp_log = atoi(e); setenv("DM_VK_SAMP_LOG", "0", 1); } first = 0; } g_x_nosetmemo = (e = getenv("DM_VK_X_NOSETMEMO")) && atoi(e); g_x_setverify = (e = getenv("DM_VK_X_SETVERIFY")) && atoi(e);
    g_x_nskipvs = 0; for (const char *q = getenv("DM_VK_X_SKIPVS"); q && *q && g_x_nskipvs < 8;) { char *n; uint64_t v = strtoull(q, &n, 16); if (n == q) break; if (v) g_x_skipvs[g_x_nskipvs++] = v; q = *n ? n + 1 : n; } }

static void x_read(void) {
    g_sub_pass = 0;
    g_order_pending = g_order_check = 0;
    int measure = g_prof_env;
    uint64_t start = measure ? tick() : 0;
    uint64_t epoch = atomic_load_explicit(&g_x_config_epoch, memory_order_acquire);
    int refresh = vk_replay_config_needs_refresh(&g_x_config_refresh, epoch);
    if (refresh) x_read_options();

    // These options also carry per-submission state or one-shot triggers.
    if (g_x_listpasses) { g_x_listpasses = 0; setenv("DM_VK_TRACE_PASS", "-1", 1); }
    const char *tp = getenv("DM_VK_TRACE_PASS"); g_x_tracepass = tp ? atoi(tp) : -1;
    { static uint64_t until, last_start = UINT64_MAX; const char *la = getenv("DM_VK_LIST_AT");   // re-arm when a later in-game capture requests a new present
      uint64_t at = la && *la ? strtoull(la, NULL, 10) : UINT64_MAX;
      if (at != UINT64_MAX && at != last_start && g_tex_frame >= at) { last_start = at; until = g_tex_frame + 2; }
      if (until && g_tex_frame < until) { g_x_tracepass = -2; g_x_listpasses = 1; g_lst_nrd = 0; VKLOG("--- submission at present %llu", (unsigned long long)g_tex_frame); } }
    { const char *w = getenv("DM_VK_WATCH"); static char last[40]; if (!w || !*w || !strcmp(w, "0")) g_watch_off = -1;
      else if (strcmp(w, last)) { g_watch_off = strtoll(w, NULL, 16); const char *h = strchr(w, '#'); g_watch_n = h ? atoi(h + 1) : 20; }
      snprintf(last, sizeof last, "%s", w ? w : ""); }
    { const char *w = getenv("DM_VK_UBO_LOG"); static char last[40]; if (!w || !*w || !strcmp(w, "0")) g_ubolog_key = 0;
      else if (strcmp(w, last)) { g_ubolog_key = strtoull(w, NULL, 16); const char *h = strchr(w, '#'); g_ubolog_n = h ? atoi(h + 1) : 40; }
      snprintf(last, sizeof last, "%s", w ? w : ""); }
    if (g_x_traceframe_on) { g_x_traceframe_on = 0; setenv("DM_VK_TRACE_FRAME", "", 1); }   // one submission traced
    { const char *tf = getenv("DM_VK_TRACE_FRAME"); snprintf(g_x_traceframe, sizeof g_x_traceframe, "%s", tf && strcmp(tf, "0") ? tf : ""); }
    { const char *tz = getenv("DM_VK_TRACE_SIZE"); snprintf(g_x_tracesize, sizeof g_x_tracesize, "%s", tz ? tz : ""); }
    if (measure) {
        g_config_ns += tick() - start;
        g_config_reads += refresh;
        g_config_submissions++;
    }
}

// ---------------- conditional rendering (profile render_cond) ----------------
// As nvn_mtl.m (OP_RENDER_COND): SetRenderEnableConditional draws while the 64-bit counters of the reports at addr and addr + 16 are equal / differ, until SetRenderEnable(true).
// Evaluated on the CPU at replay from the records in memory: a report replayed earlier in this submission is not written yet (that happens when the GPU completes), so a timestamp
// one counts with its known counter 0 (vk_sub_complete writes 0 there under the key) and any other one is unknown, which keeps drawing. Inside a block evaluated false, draws and
// clears are dropped. Mario vs. Donkey Kong (gsys, as Tears of the Kingdom and Animal Crossing) clears its HDR scene target under such a condition after lighting it: drawn
// anyway, its levels were black under the HUD
static int g_rc_skip;   // a render-enable block evaluated false is active
#define RC_PEND 256
static struct { uint64_t addr; int kind; } g_rc_pend[RC_PEND]; static int g_rc_npend;   // reports replayed in this submission: kind 1 = timestamp (counter 0), 2 = another counter (unknown)
// Addresses ever written by a non-timestamp report: conditions on them keep drawing. A set that grows: the fixed 4096-slot table this was filled up in The Legend of
// Zelda: Ocarina of Time (its reports move through their buffer as the camera turns), after which every report and every condition walked all 4096 slots (0.9 s of the
// replay thread's 4.4 s over 8 s of camera turns, Odin 3) and new addresses were no longer recorded. Replay thread only
static nvn_hmap g_rc_occ = {.klen = 8};
static void rc_occ_add(uint64_t a) {
    if (nvn_hm_get(&g_rc_occ, &a)) return;
    nvn_hm_put(&g_rc_occ, &a, (void *)1);
    if (g_rc_occ.n >= 4096 && !(g_rc_occ.n & (g_rc_occ.n - 1))) VKLOG("render conditions: %u addresses written by occlusion reports so far", g_rc_occ.n);
}
static int rc_occ_has(uint64_t a) { return nvn_hm_get(&g_rc_occ, &a) != NULL; }
static void rc_note(uint64_t a, int kind) {
    if (kind == 2) rc_occ_add(a);
    for (int i = 0; i < g_rc_npend; i++) if (g_rc_pend[i].addr == a) { g_rc_pend[i].kind = kind; return; }
    if (kind == 2) return;   // (g_rc_occ holds it. Appended here too, a submission's occlusion reports filled the table and a timestamp report after them was not noted, so a
                             // condition on it read memory, not yet written, instead of its known counter 0. Ocarina of Time (DeathKhan/nx2android) clears its 768x432 target under
                             // such a condition at each bind and reports once: the later clears wiped the scene copy, opaque water)
    if (g_rc_npend < RC_PEND) { g_rc_pend[g_rc_npend].addr = a; g_rc_pend[g_rc_npend++].kind = kind; }
    else { static int said; if (!said) { said = 1; VKLOG("render conditions: more than %d timestamp reports in a submission, the rest read memory", RC_PEND); } }
}
static int rc_value(uint64_t a, uint64_t *v) {   // 0 = unknown at replay time
    if (rc_occ_has(a)) return 0;
    for (int i = g_rc_npend - 1; i >= 0; i--) if (g_rc_pend[i].addr == a) { if (g_rc_pend[i].kind != 1) return 0; *v = 0; return 1; }
    return vk_rc_operand(a, v);
}
static void render_cond(const p_render_cond *rc) {
    if (rc->mode >= 2) { g_rc_skip = rc->mode == 3; return; }
    uint64_t x = 0, y = 0; int known = rc->addr <= UINT64_MAX - 24 && (rc_value(rc->addr, &x) & rc_value(rc->addr + 16, &y));
    g_rc_skip = known && (rc->mode ? x == y : x != y);
    if (g_x_tracepass == -2) { int k0 = -1, k1 = -1; for (int i = 0; i < g_rc_npend; i++) { if (g_rc_pend[i].addr == rc->addr) k0 = g_rc_pend[i].kind; if (g_rc_pend[i].addr == rc->addr + 16) k1 = g_rc_pend[i].kind; }
        VKLOG("--- render condition mode %d at %#llx: %s (%s), memory %llu / %llu, occlusion-written %d / %d, pending kind %d / %d", rc->mode, (unsigned long long)rc->addr, g_rc_skip ? "skip" : "draw", known ? "known" : "unknown",
            (unsigned long long)x, (unsigned long long)y, rc_occ_has(rc->addr), rc_occ_has(rc->addr + 16), k0, k1); }
}

// Startup-only diagnostic switches; the native path bypasses the classifier.
static int g_rs_audit, g_rs_probe, g_rs_observe, g_rs_replay, g_rs_scopes;
static const uint8_t *g_rs_scope_end;
// Only the present producer publishes frame epochs. The replay thread owns
// the latch; internal submission cuts never change its target.
static unsigned g_rs_frame_request; // 0 disables the experimental coordinator
static uint64_t g_rs_frame_packet; // present id in upper 56 bits, percent in low 8
static nx_rs_frame_state g_rs_frame={0,100};
static unsigned g_rs_recorded_passes,g_rs_recorded_frame;
// Renderer scaling is available by default; explicit engine-side overrides take precedence.
int vk_rs_live_available(void) {
    static int cached=-1;
    int v=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
    if (v<0) {
        const char *e=getenv("DM_VK_RESOLUTION_LIVE");
        const char *diagnostic=getenv("DM_VK_RESOLUTION_TARGET_PERCENT"),*adaptive=getenv("DM_VK_RESOLUTION_ADAPTIVE");
        v=(e ? atoi(e)!=0 : !diagnostic && !(adaptive && atoi(adaptive))) &&
            nx_engine_scale(getenv("DM_DYN_SCALE"),0.95f)==1.0f &&
            nx_engine_scale(getenv("DM_RENDER_SCALE"),1.0f)==1.0f;
        __atomic_store_n(&cached,v,__ATOMIC_RELEASE);
    }
    return v;
}
// Synchronous replay only needs immutable command snapshots at nonnative targets.
static int g_rs_sync_snapshot;
int vk_rs_wants_sync_snapshot(void) {
    uint64_t packet=__atomic_load_n(&g_rs_frame_packet,__ATOMIC_ACQUIRE);
    return g_rs_scopes && packet && nx_rs_percent(packet)!=100;
}
void vk_rs_set_sync_snapshot(int on) { g_rs_sync_snapshot=on; }
// Upper bits: scaled passes actually recorded; lower 8: latched target.
// This is not the effective scale of the entire frame.
unsigned vk_rs_live_recorded(void) {return __atomic_load_n(&g_rs_recorded_frame,__ATOMIC_ACQUIRE);}
int vk_rs_set_scale_request(unsigned percent) {
    if (!nx_rs_scale_step(percent) || !__atomic_load_n(&g_rs_frame_request,__ATOMIC_ACQUIRE)) return 0;
    __atomic_store_n(&g_rs_frame_request,percent,__ATOMIC_RELEASE);
    return 1;
}
void vk_rs_publish_source_frame(uint64_t present) {
    unsigned p=__atomic_load_n(&g_rs_frame_request,__ATOMIC_ACQUIRE);
    if (g_rs_scopes) {
        __atomic_store_n(&g_rs_recorded_frame,(g_rs_recorded_passes<<NX_RS_PERCENT_BITS)|g_rs_frame.target,__ATOMIC_RELEASE);
        g_rs_recorded_passes=0;
    }
    if (!p || !present || present>(UINT64_MAX>>NX_RS_PERCENT_BITS)) return;
    __atomic_store_n(&g_rs_frame_packet,(present<<NX_RS_PERCENT_BITS)|p,__ATOMIC_RELEASE);
}
static void resolution_latch_frame(void) {
    uint64_t packet=__atomic_load_n(&g_rs_frame_packet,__ATOMIC_ACQUIRE);
    uint64_t epoch=packet>>NX_RS_PERCENT_BITS;
    if (epoch<=g_rs_frame.epoch) return;
    unsigned p=nx_rs_percent(packet), old=g_rs_frame.target;
    int active=vk_rs_cache_has_scaled();
    int action=nx_rs_frame_latch(&g_rs_frame,epoch,p,active,0);
    if(action==NX_RS_FRAME_RESTORE) {
        if(!vk_rs_cache_restore_all()) {
            VKLOG("[resolution-frame] epoch=%llu requested=%u target=%u restore failed; prior state retained",(unsigned long long)epoch,p,old);
            return;
        }
        action=nx_rs_frame_latch(&g_rs_frame,epoch,p,0,0);
    }
    if(action==NX_RS_FRAME_ACCEPT && old!=p) vk_rs_release_dormant();
    if(action==NX_RS_FRAME_ACCEPT && (old!=p || epoch==1))
        VKLOG("[resolution-frame] epoch=%llu target=%u backing=%s; target is not effective scale",(unsigned long long)epoch,p,vk_rs_cache_has_scaled()?"mixed/physical":"native");
}
#include "gfx_vk_resolution_compute_probe.inc"
static nx_rs_raster g_rs_raster;
static int g_rs_pass_scaled;
#include "gfx_vk_resolution_work.h"
static nx_rs_work g_rs_work;
static void rs_scene_frame(unsigned percent,uint64_t epoch);
static void exec_begin(int continuing) {   // internal segments retain the current logical NVN and conditional state
    static int inited; if (!inited) {
        inited = 1;
        const char *audit = getenv("DM_VK_RESOLUTION_AUDIT"), *probe = getenv("DM_VK_RESOLUTION_PROBE");
        g_rs_audit = audit && atoi(audit) != 0;
        g_rs_probe = probe && atoi(probe) != 0;
        g_rs_observe = g_rs_audit || g_rs_probe;
        const char *replay = getenv("DM_VK_RESOLUTION_REPLAY_CHECK");
        int live=vk_rs_live_available();
        g_rs_replay = live || (replay && atoi(replay) != 0);
        const char *scopes=getenv("DM_VK_RESOLUTION_LIFETIME_SCOPES");
        g_rs_scopes=g_rs_replay && scopes && atoi(scopes)!=0; // explicit replay experiment
        if (live) g_rs_scopes=1;
        const char *target=getenv("DM_VK_RESOLUTION_TARGET_PERCENT");
        if (g_rs_replay && target && *target) {
            char *end=NULL; long p=strtol(target,&end,10);
            if (end && !*end && p>=NX_RS_MIN && p<=NX_RS_MAX && nx_rs_scale_step((unsigned)p)) __atomic_store_n(&g_rs_frame_request,(unsigned)p,__ATOMIC_RELEASE);
        }
        const char *adaptive=getenv("DM_VK_RESOLUTION_ADAPTIVE");
        int adaptive_on=g_rs_replay && adaptive && atoi(adaptive);
        if (adaptive_on || live)
            __atomic_store_n(&g_rs_frame_request,100u,__ATOMIC_RELEASE);
        // Scope authorization is independent of the historical graph.
        // Capture addresses at cache insertion when a nonnative target is
        // possible, including the native warmup of adaptive mode.
        g_rs_scopes=g_rs_scopes && (live || adaptive_on ||
            (__atomic_load_n(&g_rs_frame_request,__ATOMIC_ACQUIRE)>0 &&
             __atomic_load_n(&g_rs_frame_request,__ATOMIC_RELAXED)!=100));
        __atomic_store_n(&g_vk_rs_tracking,
            (g_rs_audit?VK_RS_TRACK_GRAPH:0)|(g_rs_scopes?VK_RS_TRACK_PROVENANCE:0),__ATOMIC_RELAXED);
        const char *compute_probe=getenv("DM_VK_RESOLUTION_COMPUTE_PROBE");
        if (compute_probe && atoi(compute_probe)) resolution_probe_compute();
        state_reset(); compute_fault_init(); crash_add_note_hook(build_dump); prewarm_start(); compute_warm_start();
    }
    if (!continuing) { g_rc_npend = 0; g_rc_skip = 0; }
    { void vk_tex_release_drain(void); vk_tex_release_drain(); }   // Finalized textures' CPU-written marks that no queued job needs any more (gfx_vk_tex.c)
    g_rs_pass_scaled = 0;
    S.pass_open = 0; S.bound_pipe = VK_NULL_HANDLE; g_cb_draws = 0; g_ord_parts = 0; g_psplit_now = 0; g_set_epoch++; x_read();
    if (!continuing && g_rs_replay && __atomic_load_n(&g_rs_frame_request,__ATOMIC_ACQUIRE)) resolution_latch_frame();
    if (!continuing && g_rs_replay) {
        nx_rs_work_frame(&g_rs_work,g_rs_frame.epoch);
        rs_scene_frame(g_rs_frame.target,g_rs_frame.epoch);
    }
    if (g_prof_on) { extern uint64_t g_pkg_ns, g_pkg_n; memset(g_prof_ns, 0, sizeof g_prof_ns); g_prof_t0 = tick(); g_prof_pkg0 = g_pkg_ns; g_prof_npkg0 = g_pkg_n; g_prof_pipes0 = g_vkst.pipes_built; }
    { extern volatile int g_vk_samp_log; if (g_vk_samp_log > 0) VKLOG("submission begins (present %llu, thread %d)", (unsigned long long)g_tex_frame, (int)gettid()); }
}

void vk_exec_reset(void) { exec_begin(0); }
void vk_exec_resume(void) { exec_begin(1); }

// ---------------- render passes ----------------
// A pass is begun lazily: begin_pass() only sets it up (pass_open 2), and the first command that must run inside it begins it (pass_commit, pass_open 1).
// Until then a clear of a whole attachment becomes that attachment's load op, so a tiler clears in tile memory instead of loading the
// attachment from memory and clearing it with a draw; a pass that is set up and never used is dropped.
static VkRenderingAttachmentInfo P_ca[8], P_da, P_sa; static VkRenderingInfo P_ri; static int P_cleared;
// Actual color-clear destinations (after alias routing); P_cleared remains the pending load-op flag.
static unsigned P_color_cleared;
// Potential color writers from commands actually recorded, not merely prepared.
static unsigned P_color_drawn, g_draw_color_candidates;
static VkImageAspectFlags P_ds_drawn, g_draw_ds_candidates;
static unsigned P_plain_alias_loaded, P_plain_alias_active;
static unsigned color_draw_candidates(const uint32_t masks[8], unsigned ncol, int discard) {
    unsigned slots = 0;
    if (!discard) for (unsigned i = 0; i < ncol && i < 8; ++i)
        if (masks[i] & 15u) slots |= 1u << i;
    return slots;
}
static void note_color_draw(unsigned count) {
    if (count) {
        P_color_drawn |= g_draw_color_candidates;
        P_ds_drawn |= g_draw_ds_candidates;
    }
}
// NVN may bind one subresource in multiple colour slots while masking all but
// one writer. Separate Vulkan attachments would load/store the same image twice
// (MK8's full-resolution normals in slots 3/4), which can lose the writer's contents.
// Keep writable aliases and route inactive duplicates to the first writer, or
// the first slot when none writes. Distinct views/layers are never combined.
static VkImageView P_alias_views[8]; static uint8_t P_alias[8];
static uint32_t P_alias_slots;
static void color_alias_map(uint32_t n, const VkImageView views[8], uint32_t mask, uint8_t map[8]) {
    for (uint32_t i=0;i<8;i++) map[i]=(uint8_t)i;
    for (uint32_t i=0;i<n && i<8;i++) if (views[i] && map[i]==i) {
        uint32_t keep=i;
        for (uint32_t j=0;j<n && j<8;j++) if (views[j]==views[i] && ((mask>>(4*j))&15u)) {keep=j;break;}
        for (uint32_t j=0;j<n && j<8;j++) if (j!=keep && views[j]==views[i] && !((mask>>(4*j))&15u)) map[j]=(uint8_t)keep;
    }
}
// Only slots with duplicate non-null views can change alias routing.
static uint32_t color_alias_slots(uint32_t n, const VkImageView views[8]) {
    uint32_t slots=0;
    for (uint32_t i=0;i<n && i<8;i++) if (views[i])
        for (uint32_t j=i+1;j<n && j<8;j++) if (views[i]==views[j])
            slots |= (1u<<(4*i)) | (1u<<(4*j));
    return slots;
}
static uint32_t color_writer_slots(uint32_t mask) {
    return (mask | (mask>>1) | (mask>>2) | (mask>>3)) & 0x11111111u;
}
static void bind_chmask(uint32_t mask) {
    if (S.pass_open && P_alias_slots &&
        ((color_writer_slots(mask)^color_writer_slots(S.chmask.mask)) & P_alias_slots)) {
        uint8_t map[8];color_alias_map((uint32_t)S.ncol,P_alias_views,mask,map);
        if (memcmp(map,P_alias,sizeof map)) vk_end_pass();
    }
    S.chmask.mask=mask;
}

// Render passes. Adreno's driver spent about 40 µs in each vkCmdBeginRendering (a quarter of the replay thread in Xenoblade Chronicles 3's battles, 128 passes a
// frame); a VkRenderPass is made once per set of formats and load operations, and an imageless framebuffer once per set of attachment descriptions, and passes
// then begin with vkCmdBeginRenderPass (the battle's replay went from about 20 to 17.5 ms a frame). Pipelines are made against a compatible render pass (the same
// formats, every load operation LOAD). DM_VK_RP=0 (start-up): dynamic rendering
typedef struct { uint32_t ncol, cfmt[8], cload[8], dfmt, dload, sload, dstore, samples, cstore[8]; } rpkey;   // cstore: 0 (memset) STORE; DONT_CARE for slot 0's scratch (DM_VK_SLOT0_FILL)
typedef struct { VkRenderPass rp; uint32_t w, h, layers, n; struct { uint32_t usage, flags, w, h, layers, fmt, fmt2, fmt3, fmt4; } a[9]; } fbkey;   // fmt2..fmt4: a format-listed image's other formats (an imageless framebuffer names the image's whole list)
static nvn_hmap g_rps = {.klen = sizeof(rpkey)}, g_fbs = {.klen = sizeof(fbkey)}; static pthread_mutex_t g_rp_mu = PTHREAD_MUTEX_INITIALIZER;
// Without dynamic rendering (a Vulkan 1.1 / 1.2 device, V.has_dynrender) passes must be render pass objects, whatever DM_VK_RP says (vk_init refuses a device with neither)
static int rp_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_RP"); on = V.has_imageless && (!V.has_dynrender || !(e && !atoi(e))); VKLOG("passes: %s", on ? "render pass objects with imageless framebuffers" : "dynamic rendering"); } return on; }
static int fmt_has_depth(uint32_t f) { return f && f != VK_FORMAT_S8_UINT; }
static int fmt_has_stencil(uint32_t f) { return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_S8_UINT || f == VK_FORMAT_D16_UNORM_S8_UINT; }
static VkRenderPass rp_get(const rpkey *k) {
    pthread_mutex_lock(&g_rp_mu); VkRenderPass rp = nvn_hm_get(&g_rps, k);
    if (!rp) {
        VkAttachmentDescription2 ad[9]; VkAttachmentReference2 cr[8], dr; uint32_t na = 0;
        for (uint32_t i = 0; i < k->ncol; i++) {
            if (!k->cfmt[i]) { cr[i] = (VkAttachmentReference2){VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL, VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT}; continue; }
            ad[na] = (VkAttachmentDescription2){VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, NULL, 0, (VkFormat)k->cfmt[i], (VkSampleCountFlagBits)k->samples, (VkAttachmentLoadOp)k->cload[i], (VkAttachmentStoreOp)k->cstore[i],
                VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
            cr[i] = (VkAttachmentReference2){VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL, na++, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT};
        }
        if (k->dfmt) {
            int hd = fmt_has_depth(k->dfmt), hs = fmt_has_stencil(k->dfmt);
            ad[na] = (VkAttachmentDescription2){VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, NULL, 0, (VkFormat)k->dfmt, (VkSampleCountFlagBits)k->samples,
                hd ? (VkAttachmentLoadOp)k->dload : VK_ATTACHMENT_LOAD_OP_DONT_CARE, hd ? (VkAttachmentStoreOp)k->dstore : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                hs ? (VkAttachmentLoadOp)k->sload : VK_ATTACHMENT_LOAD_OP_DONT_CARE, hs ? (VkAttachmentStoreOp)k->dstore : VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
            dr = (VkAttachmentReference2){VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL, na++, VK_IMAGE_LAYOUT_GENERAL, (hd ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (hs ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)};
        }
        VkSubpassDescription2 sd = {VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, NULL, 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 0, NULL, k->ncol, cr, NULL, k->dfmt ? &dr : NULL, 0, NULL};
        VkRenderPassCreateInfo2 ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2, NULL, 0, na, ad, 1, &sd, 0, NULL, 0, NULL};
        if (vkCreateRenderPass2(V.dev, &ci, NULL, &rp)) { VKRED_ONCE(70, "vkCreateRenderPass2 failed"); rp = VK_NULL_HANDLE; } else nvn_hm_put(&g_rps, k, rp);
    }
    pthread_mutex_unlock(&g_rp_mu); return rp;
}
static VkRenderPass rp_compat(uint32_t ncol, const uint32_t *cfmt, uint32_t dfmt, uint32_t samples) {   // for pipelines: every load operation LOAD
    rpkey k; memset(&k, 0, sizeof k); k.ncol = ncol; for (uint32_t i = 0; i < ncol && i < 8; i++) { k.cfmt[i] = cfmt[i]; k.cload[i] = VK_ATTACHMENT_LOAD_OP_LOAD; }
    k.dfmt = dfmt; k.dload = k.sload = VK_ATTACHMENT_LOAD_OP_LOAD; k.dstore = VK_ATTACHMENT_STORE_OP_STORE; k.samples = samples ? samples : 1; return rp_get(&k);
}
static VkFramebuffer fb_get(const fbkey *k) {
    pthread_mutex_lock(&g_rp_mu); VkFramebuffer fb = nvn_hm_get(&g_fbs, k);
    if (!fb) {
        VkFramebufferAttachmentImageInfo ai[9]; VkFormat vf[9][4];
        for (uint32_t i = 0; i < k->n; i++) { uint32_t c[4] = {k->a[i].fmt, k->a[i].fmt2, k->a[i].fmt3, k->a[i].fmt4}, nf = 0;   // the image's list, without the unset entries (its own format first)
            for (int j = 0; j < 4; j++) if (c[j] || (j == 0 && !nf)) vf[i][nf++] = (VkFormat)c[j];
            ai[i] = (VkFramebufferAttachmentImageInfo){VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO, NULL, k->a[i].flags, k->a[i].usage, k->a[i].w, k->a[i].h, k->a[i].layers, nf, vf[i]}; }
        VkFramebufferAttachmentsCreateInfo aci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO, NULL, k->n, ai};
        VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, &aci, VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT, k->rp, k->n, NULL, k->w, k->h, k->layers};
        if (vkCreateFramebuffer(V.dev, &ci, NULL, &fb)) { VKRED_ONCE(71, "vkCreateFramebuffer failed"); fb = VK_NULL_HANDLE; } else nvn_hm_put(&g_fbs, k, fb);
    }
    pthread_mutex_unlock(&g_rp_mu); return fb;
}
// the attachments begin_pass found, for the render pass begin: each colour slot's (and the depth's) image, view, view format and layers, size at the view's level
static struct { vkimg_t *im; VkImageView v; uint32_t fmt, layers, w, h, bc_lv, bc_ly, bc_nly; VkImageSubresourceRange range; } P_att[9];   // (bc_*: a block-compressed image's stand-in, the level and layers this pass draws)

// Distinct views may bind overlapping subresources of one image. Do not
// merge them by storage identity: their formats and clear ranges may differ.
static int attachment_span_overlap(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
    return an && bn && (a <= b ? b - a < an : a - b < bn);
}
static int attachment_views_overlap(VkImage a, const VkImageSubresourceRange *ar,
                                    VkImage b, const VkImageSubresourceRange *br) {
    return a && a == b && (ar->aspectMask & br->aspectMask) &&
        attachment_span_overlap(ar->baseMipLevel, ar->levelCount, br->baseMipLevel, br->levelCount) &&
        attachment_span_overlap(ar->baseArrayLayer, ar->layerCount, br->baseArrayLayer, br->layerCount);
}
static void note_color_attachment_overlap(int ncol) {
    static unsigned reports;
    if (reports >= 16) return;
    for (int i = 0; i < ncol && i < 8; ++i) {
        if (!P_ca[i].imageView || !P_att[i].im) continue;
        for (int j = i+1; j < ncol && j < 8; ++j) {
            if (!P_ca[j].imageView || !P_att[j].im) continue;
            const VkImageSubresourceRange *a = &P_att[i].range, *b = &P_att[j].range;
            if (!attachment_views_overlap(P_att[i].im->img, a, P_att[j].im->img, b)) continue;
            VKLOG("[attachment-overlap] present=%llu slots=%d,%d same_view=%d formats=%u,%u masks=%x,%x mip=%u+%u,%u+%u layer=%u+%u,%u+%u",
                  (unsigned long long)g_tex_frame, i, j, P_ca[i].imageView == P_ca[j].imageView,
                  P_att[i].fmt, P_att[j].fmt, (S.chmask.mask >> (4*i)) & 15u, (S.chmask.mask >> (4*j)) & 15u,
                  a->baseMipLevel, a->levelCount, b->baseMipLevel, b->levelCount,
                  a->baseArrayLayer, a->layerCount, b->baseArrayLayer, b->layerCount);
            if (++reports >= 16) return;
        }
    }
}

// Phase 0: inspect attachment groups without changing image sizes or GPU work.
// A candidate is NOT a proven scalable pass; shader and later resource consumers
// must also be classified before allocating any physical-size variant.
// Opt-in private raster exercise. Never bind a guest image or change cached
// viewport/scissor state. Clear rectangles and render area use physical extents.
static int resolution_probe_raster(vk_rs_images *images) {
    if (!V.has_dynrender) return 0;
    vk_rs_variant *color = NULL, *depth = images->slot[8];
    for (int i=0; i<8; i++) if (images->slot[i]) { color=images->slot[i]; break; }
    if (!color || !depth || color->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
        color->layout != VK_IMAGE_LAYOUT_GENERAL || depth->layout != VK_IMAGE_LAYOUT_GENERAL ||
        color->physical_w != depth->physical_w || color->physical_h != depth->physical_h ||
        color->logical_w != depth->logical_w || color->logical_h != depth->logical_h) return 0;
    nx_rs_raster r;
    if (!nx_rs_raster_init(&r,color->logical_w,color->logical_h,color->physical_w,color->physical_h)) return 0;
    nx_rs_raster_rect rect;
    if (!nx_rs_clip_scissor(&r, (int32_t)(r.lw/4), (int32_t)(r.lh/4), r.lw/2, r.lh/2, 0, &rect)) return 0;
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, color->view,
        VK_IMAGE_LAYOUT_GENERAL, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo da = ca; da.imageView = depth->view;
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0,0},{r.pw,r.ph}}, 1, 0, 1, &ca,
        (depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? &da : NULL,
        (depth->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? &da : NULL};
    VkClearAttachment clears[2] = {{VK_IMAGE_ASPECT_COLOR_BIT,0,{.color={{0.25f,0.5f,0.75f,1.0f}}}},
        {depth->aspect,0,{.depthStencil={0.375f,3}}}};
    VkClearRect cr = {{{(int32_t)rect.x,(int32_t)rect.y},{rect.w,rect.h}},0,1};
    VkCommandBuffer cb = vk_cmd();
    vk_img_barrier_all(cb);
    vkCmdBeginRendering(cb, &ri);
    vkCmdClearAttachments(cb, 2, clears, 1, &cr);
    vkCmdEndRendering(cb);
    vk_img_barrier_all(cb);
    return 1;
}
static void resolution_observe_pass(void) {
    if (g_rs_audit) {
        vkimg_t *owners[9];
        for (int i=0;i<9;i++) owners[i]=P_att[i].im;
        vk_rs_note_group(owners,9);
    }
    static uint64_t total, eligible, blocked[8], pixels, planned_pixels;
    nx_rs_group group = {0};
    for (int i = 0; i < 9; i++) {
        const vkimg_t *im = P_att[i].im;
        if (!im) continue;
        uint32_t flags = 0;
        if (im->novl) flags |= NX_RS_ALIAS;
        if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) flags |= NX_RS_STORAGE;
        if (im->target != NVN_TEXTURE_TARGET_2D || im->d != 1 || im->layers != 1) flags |= NX_RS_NON_2D;
        if (im->samples != 1) flags |= NX_RS_MULTISAMPLE;
        if (im->packaged || im->lin_mem || (im->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) flags |= NX_RS_GUEST_DATA;
        const vkfmt_t *fmt = vk_fmt(im->nvn_format);
        if (!im->pool || !fmt || fmt->compressed || im->bc_of || im->bc_draw || im->levels != 1 ||
            P_att[i].w != im->w || P_att[i].h != im->h || P_att[i].layers != 1) flags |= NX_RS_SPECIAL_VIEW;
        nx_rs_add(&group, P_att[i].w, P_att[i].h, flags);
    }
    if (!group.n) group.blockers |= NX_RS_INVALID;
    nx_rs_extent extent;
    if (nx_rs_plan(&group, 75, V.props.limits.maxFramebufferWidth, V.props.limits.maxFramebufferHeight, &extent)) {
        eligible++;
        pixels += (uint64_t)group.w * group.h;
        planned_pixels += (uint64_t)extent.w * extent.h;
        // One opt-in offscreen allocation/clear transaction. No guest image
        // is read, written or replaced, and all allocations retire by fence.
        if (g_rs_probe && P_att[8].im && group.n >= 2) {
            g_rs_probe = 0;
            g_rs_observe = g_rs_audit;
            const vkimg_t *logical[VK_RS_GROUP_SIZE] = {0};
            for (int i = 0; i < VK_RS_GROUP_SIZE; i++) logical[i] = P_att[i].im;
            vk_rs_images images = {0};
            int first = vk_rs_group_migrate(&images, logical, extent.w, extent.h);
            int unchanged = first ? vk_rs_group_migrate(&images, logical, extent.w, extent.h) : 0;
            // Exercise the real owner-handle exchange on detached owners.
            // No guest image or guest cache mapping is ever modified by this probe.
            vkimg_t detached[VK_RS_GROUP_SIZE] = {0};
            vkimg_t *owners[VK_RS_GROUP_SIZE] = {0};
            if (first) for (unsigned i=0;i<VK_RS_GROUP_SIZE;i++) if (images.slot[i]) {
                vk_rs_variant *v=images.slot[i];
                detached[i]=*logical[i];
                detached[i].img=v->image; detached[i].mem=v->memory;
                detached[i].sub=NULL; detached[i].full=VK_NULL_HANDLE;
                detached[i].layout=v->layout; detached[i].rs_backing=v;
                owners[i]=&detached[i]; images.slot[i]=NULL;
            }
            nx_rs_extent half;
            int migrated = first && nx_rs_plan(&group, 50, V.props.limits.maxFramebufferWidth,
                                                V.props.limits.maxFramebufferHeight, &half) ?
                vk_rs_cache_exchange(owners, half.w, half.h) : 0;
            int native = first ? vk_rs_cache_exchange(owners,group.w,group.h) : 0;
            for (unsigned i=0;i<VK_RS_GROUP_SIZE;i++) if (owners[i]) images.slot[i]=owners[i]->rs_backing;
            int raster = first ? resolution_probe_raster(&images) : 0;
            uint64_t bytes = 0;
            for (int i = 0; i < VK_RS_GROUP_SIZE; i++) if (images.slot[i]) bytes += images.slot[i]->bytes;
            vk_rs_group_retire(&images);
            VKLOG("[resolution-probe] isolated group: %ux%u -> %ux%u first=%d same=%d half=%d native=%d raster=%d final_bytes=%llu; guest images unchanged",
                  group.w, group.h, extent.w, extent.h, first, unchanged, migrated, native, raster, (unsigned long long)bytes);
        }
    }
    for (unsigned i = 0; i < 8; i++) if (group.blockers & (1u << i)) blocked[i]++;
    if (g_rs_audit && ++total % 300 == 0)
        VKLOG("[resolution-audit] passes=%llu candidates=%llu logical_pixels=%llu planned_75pct_pixels=%llu blockers mixed=%llu alias=%llu storage=%llu non2d=%llu msaa=%llu guest=%llu view=%llu invalid=%llu; observation only",
              (unsigned long long)total, (unsigned long long)eligible, (unsigned long long)pixels, (unsigned long long)planned_pixels,
              (unsigned long long)blocked[0], (unsigned long long)blocked[1], (unsigned long long)blocked[2], (unsigned long long)blocked[3],
              (unsigned long long)blocked[4], (unsigned long long)blocked[5], (unsigned long long)blocked[6], (unsigned long long)blocked[7]);
}

// Before a pass that goes on with a depth buffer (loads it), one texel of its depth is copied out: a transfer read makes Adreno's driver drop the buffer's
// low-resolution depth (LRZ), which it otherwise kept from earlier passes even within one command buffer. NEO's menu → field wipe drew whole 32x32 squares of
// its old frame brown for two frames (the overlay's tiles rejected); with the read, never. Copying the colour target out instead, or a barrier alone, did not help.
// Depth-only buffers too: 13 Sentinels: Aegis Rim draws its frame (206 sprites, depth test off) and then copies it to the window in one quad, both passes on one
// D32; the quad's second triangle came out as a checkerboard of stale bins in every frame (either diagonal; a command-buffer cut or this read cleared it, the
// depth attachment not loaded did not). write: the texel is also written back (unchanged), a transfer write. DM_VK_LRZ_TOUCH=0 (a DM_CTL "env" line) leaves both touches out
static void lrz_record_touch(VkCommandBuffer cb, vkimg_t *im, VkBuffer b, int write) {
    VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {0, 0, 0}, {1, 1, 1}};
    if (g_lrz_touch & LRZ_CORNER) {
        const vk_rs_variant *v=im->rs_backing;
        uint32_t w=v?v->physical_w:im->w,h=v?v->physical_h:im->h;
        if (w && h) c.imageOffset=(VkOffset3D){(int32_t)w-1,(int32_t)h-1,0};
    }
    vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &c); vk_img_barrier_all(cb);   // (begin_pass's barrier already ordered it after the writes)
    if (write) { vkCmdCopyBufferToImage(cb, b, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c); vk_img_barrier_all(cb); }
}
static void lrz_touch(vkimg_t *im, int write) {
    static VkBuffer b; static VkDeviceMemory m;
    if (!im || !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || im->samples > 1) return;   // (multisampled images cannot be copied to a buffer)
    if (!b) { VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 256, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &b)); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, b, &rq);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, b, m, 0)); }
    lrz_record_touch(vk_cmd(), im, b, write);
}
// The depth image of the last pass that had one. When a pass draws with another, that one gets the texel written back: Adreno otherwise applied its LRZ in later
// passes on other depth buffers and rejected whole triangles there. Xenoblade Chronicles 3's cloud layer (one 720-index dome drawn into a 200x112 target, its D32
// depth downsampled from the scene's 776x440 D24S8 by a shader writing gl_FragDepth) lost whole triangles while the camera turned and kept losing them with the
// camera still at some angles: a primitive-ID dump showed whole triangles missing, triangles reaching past the screen edge kept, the same with the dome's depth
// forced to a constant; the dome drawn with gl_FragDepth written (no LRZ for it) lost none in 47 frames. Reading the dome's depth buffer before its pass (the
// read above), or writing it back, did not help; writing back every depth buffer before every pass that loads one did (0 broken frames of 53 against 17 of 46,
// GPU +1 ms), as did writing back only the one a pass switches away from (0 genuine drops in about 140 frames, GPU +0.6-0.8 ms of 13-18)
static vkimg_t *g_lrz_prev;
void vk_lrz_forget(vkimg_t *im) { if (g_lrz_prev == im) g_lrz_prev = NULL; }   // an image dropped (gfx_vk_tex.c img_drop)
// A LOAD may preserve only part of its old contents. Establish the latest
// compatible bytes before the Vulkan pass opens and before marking a writer.
static int plain_alias_prepare_loads(VkCommandBuffer cb) {
    P_plain_alias_loaded = 0;
    if (!vk_tex_plain_alias_enabled()) return 1;
    for (unsigned i = 0; i < P_ri.colorAttachmentCount && i < 8; ++i) {
        vkimg_t *im = P_att[i].im;
        if (!im || !im->plain_alias_layout.bpb || !P_ca[i].imageView) continue;
        if (P_ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) {
            if (!vk_tex_plain_alias_sync(cb, im)) {
                P_plain_alias_loaded=0;
                return 0;
            }
            if (vk_tex_plain_alias_compute_base(im)) P_plain_alias_loaded |= 1u << i;
        }
    }
    // Mark only after all LOADs have consumed the pre-pass contents. The
    // legacy sequence still names the potential writer until pass end.
    for (unsigned i = 0; i < P_ri.colorAttachmentCount && i < 8; ++i)
        if (P_ca[i].imageView) vk_tex_plain_alias_bind_attachment(P_att[i].im);
    return 1;
}
// 0: no pass could be begun (no render pass or framebuffer, and no dynamic rendering to fall back on): the caller records nothing that needs one
static int pass_commit(void) {
    if (S.pass_open != 2) return S.pass_open == 1;
    if (!plain_alias_prepare_loads(vk_cmd())) return 0;
    vkimg_t *dim = S.daspect ? P_att[8].im : NULL;
    if ((g_lrz_touch & LRZ_SWITCH) && dim && g_lrz_prev && g_lrz_prev != dim) lrz_touch(g_lrz_prev, 1);
    if (dim) g_lrz_prev = dim;
    if ((g_lrz_touch & LRZ_READ) && dim && P_da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) lrz_touch(dim, 0);
    void vk_pass_ts(int end, uint32_t w, uint32_t h, uint32_t fmt, uint32_t draws); vk_pass_ts(0, 0, 0, 0, 0);
    if (g_rs_observe) resolution_observe_pass(); // before opening either kind of Vulkan render pass
    if (rp_on()) {
        rpkey k; memset(&k, 0, sizeof k); k.ncol = P_ri.colorAttachmentCount; k.samples = S.samples ? S.samples : 1;
        fbkey fk; memset(&fk, 0, sizeof fk); VkImageView views[9]; VkClearValue cv[9]; uint32_t na = 0;
        for (uint32_t i = 0; i < k.ncol; i++) if (P_ca[i].imageView) {
            k.cfmt[i] = P_att[i].fmt; k.cload[i] = P_ca[i].loadOp; k.cstore[i] = P_ca[i].storeOp; cv[na] = P_ca[i].clearValue; views[na] = P_ca[i].imageView;
            fk.a[na].usage = P_att[i].im->usage; fk.a[na].flags = P_att[i].im->cflags; fk.a[na].w = P_att[i].w; fk.a[na].h = P_att[i].h; fk.a[na].layers = P_att[i].layers;
            fk.a[na].fmt = P_att[i].im->fixed_fmt ? (uint32_t)P_att[i].im->fmt : P_att[i].fmt; fk.a[na].fmt2 = (uint32_t)P_att[i].im->fmt2;
            fk.a[na].fmt3 = (uint32_t)P_att[i].im->fmt_cls[0]; fk.a[na].fmt4 = (uint32_t)P_att[i].im->fmt_cls[1]; na++; }   // (a format-listed image (DM_VK_UBWC): its whole list, as imageless framebuffers require)
        if (P_ri.pDepthAttachment || P_ri.pStencilAttachment) {
            k.dfmt = P_att[8].fmt; k.dload = P_da.loadOp; k.sload = P_sa.imageView ? P_sa.loadOp : VK_ATTACHMENT_LOAD_OP_DONT_CARE; k.dstore = P_da.storeOp;
            cv[na] = P_da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? P_da.clearValue : P_sa.clearValue; if (P_sa.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) cv[na].depthStencil.stencil = P_sa.clearValue.depthStencil.stencil;
            views[na] = P_da.imageView;
            fk.a[na].usage = P_att[8].im->usage; fk.a[na].flags = P_att[8].im->cflags; fk.a[na].w = P_att[8].w; fk.a[na].h = P_att[8].h; fk.a[na].layers = P_att[8].layers; fk.a[na].fmt = P_att[8].fmt; na++; }
        VkRenderPass rp = rp_get(&k);
        fk.rp = rp_compat(k.ncol, k.cfmt, k.dfmt, k.samples); fk.w = P_ri.renderArea.extent.width; fk.h = P_ri.renderArea.extent.height; fk.layers = P_ri.layerCount; fk.n = na;
        VkFramebuffer fb = rp && fk.rp ? fb_get(&fk) : VK_NULL_HANDLE;
        if (fb) { VkRenderPassAttachmentBeginInfo abi = {VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO, NULL, na, views};
            VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, &abi, rp, fb, P_ri.renderArea, na, cv};
            vkCmdBeginRenderPass(vk_cmd(), &rbi, VK_SUBPASS_CONTENTS_INLINE); S.rp_pass = 1; }
        else if (V.has_dynrender) { vkCmdBeginRendering(vk_cmd(), &P_ri); S.rp_pass = 0; }
        else { VKRED_ONCE(76, "render pass or framebuffer failed without dynamic rendering: pass skipped"); return 0; }   // (still pass_open 2: vk_end_pass drops it)
    } else { vkCmdBeginRendering(vk_cmd(), &P_ri); S.rp_pass = 0; }
    S.pass_open = 1; g_vkst.passes++; g_sub_pass++; g_pass_wmem = 0;
    for (int i = 0; i < 9; i++) { vkimg_t *a = P_att[i].im; if (a && a->rt_last != g_tex_frame + 1) { a->rt_frames = a->rt_last == g_tex_frame ? a->rt_frames + 1 : 1; a->rt_last = g_tex_frame + 1; } }   // (async_pipe)
    { extern uint64_t g_cmd_gen; g_cmd_gen++; }   // the bind cache starts empty in each pass: Adreno does not keep the state a pass's draws set for the next pass (XC3 drew its lighting black)
    if (g_x_tracepass == -2) { g_x_listpasses = 1; list_reads("before it, dispatches");
        char t[512]; int n = 0; static const char LO[] = "LCD";   // load ops: Load, Clear, Don't care; each attachment's image by pool offset
        for (uint32_t i = 0; i < P_ri.colorAttachmentCount; i++) if (P_ca[i].imageView && P_att[i].im) n += snprintf(t + n, sizeof t - n, " c%u=%llx:%c(%ux%u)", i, (unsigned long long)P_att[i].im->off, LO[P_ca[i].loadOp < 3 ? P_ca[i].loadOp : 2], P_att[i].im->w, P_att[i].im->h);
        if (P_ri.pDepthAttachment && P_att[8].im) n += snprintf(t + n, sizeof t - n, " d=%llx:%c(%ux%u)", (unsigned long long)P_att[8].im->off, LO[P_da.loadOp < 3 ? P_da.loadOp : 2], P_att[8].im->w, P_att[8].im->h);
        VKLOG("--- pass %d: %ux%u, colour formats %d %d, depth format %d;%s", g_sub_pass - 1, S.pass_w, S.pass_h, S.cfmt[0], S.cfmt[1], S.dfmt, t); }
    if (g_x_traceframe[0]) {   // DM_VK_TRACE_FRAME=WxH[:fmt[:fmt]] (live): trace every pass of the next submission whose targets match (a whole effect chain in one log)
        char b[48]; snprintf(b, sizeof b, "%ux%u:%d:%d", S.pass_w, S.pass_h, S.cfmt[0], S.cfmt[1]);
        g_x_tracepass = !strncmp(b, g_x_traceframe, strlen(g_x_traceframe)) ? g_sub_pass - 1 : -1; g_x_traceframe_on = 1; }
    if (g_x_tracesize[0] && g_x_tracepass < 0) {   // DM_VK_TRACE_SIZE=WxH[:format[:format]] (live): trace the next pass whose first colour target is that (passes are numbered anew each frame)
        char b[48]; snprintf(b, sizeof b, "%ux%u:%d:%d", S.pass_w, S.pass_h, S.cfmt[0], S.cfmt[1]);
        const char *h = strchr(g_x_tracesize, '#'); size_t l = h ? (size_t)(h - g_x_tracesize) : strlen(g_x_tracesize);   // #n: the (n+1)th such pass
        if (!strncmp(b, g_x_tracesize, l)) { if (h && atoi(h + 1) > 0) { snprintf(g_x_tracesize + l, sizeof g_x_tracesize - l, "#%d", atoi(h + 1) - 1); setenv("DM_VK_TRACE_SIZE", g_x_tracesize, 1); }
            else { g_x_tracepass = g_sub_pass - 1; g_x_tracesize[0] = 0; setenv("DM_VK_TRACE_SIZE", "", 1); } } }
    if (g_x_tracepass >= 0 && g_sub_pass - 1 == g_x_tracepass) VKLOG("=== traced pass %d: %ux%u, colour formats %d %d, depth format %d", g_x_tracepass, S.pass_w, S.pass_h, S.cfmt[0], S.cfmt[1], S.dfmt); g_pass_light = 0; g_pass_draws = g_pass_blended_draws = 0; g_pass_bb[0] = g_pass_bb[1] = INT32_MAX; g_pass_bb[2] = g_pass_bb[3] = INT32_MIN;
    return 1;
}
void vk_ubd_land(VkCommandBuffer cb); int vk_ubd_shadow(uint64_t a, uint64_t n, VkBuffer *buf, VkDeviceSize *off); void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst);
// DM_VK_PASSDUMP=1 (a DM_CTL "env" line; =N waits N - 1 presents first): the next submissions' passes each leave their first colour target in a buffer (up to 48 passes), written as
// DM_ROOT/pass_NN.ppm when the GPU is done (RGBA8 as is, RGBA16F clamped to 0..1, with its NaN / infinite pixel count logged)
// DM_VK_PASSDUMP_SKIP=n (read when a dump starts): leave out each submission's first n passes, to reach a frame's later passes (Xenoblade Chronicles 3's title frame has about 200);
// =WxH: start at the first pass of that size (pass numbers move by tens from frame to frame)
// DM_VK_PASSDUMP_SIZE=WxH[,WxH...] (read when a dump starts): only passes whose first colour target has one of these sizes, over every submission of the frame (no depth),
// to follow one effect's targets when the pass numbers move from frame to frame (Xenoblade Chronicles 3's 384x216 clouds)
// DM_VK_PASSDUMP_FRAMES=N (read when a dump starts): keep dumping for N presents (up to 96 dumps in all), to catch an effect that is wrong in single frames
// DM_VK_PASSDUMP_MIN_DRAWS=N (live): skip clear-only passes below N valid draws.
// DM_VK_PASSDUMP_MIN_COLORS=N (live): only dump passes with at least N attached colour targets. UE's early scene/G-buffer
// passes write multiple render targets; this avoids the final postprocessing+HUD-only captures of FFRS's missing characters.
// DM_VK_PASSDUMP_LIMIT=N (live): cap GPU readback allocations to N images (1..96), preserving memory on 8 GB phones.
// DM_VK_PASSDUMP_ALL_COLORS=1: capture every bound MRT slot, rather than only the first.
// DM_VK_PASSDUMP_STENCIL=1: capture stencil separately from depth when the attachment contains it.
// DM_VK_PASSDUMP_MAX_MB=N: 128 MB default, 16..512 MB bound for all captured buffers.
// DM_VK_PASSDUMP_RAW=1: also save exact, unclamped transfer bytes for reference comparisons.
// Each capture writes pass_dump_manifest.tsv with present/pass, target slot, mip/layer, format, pool and raw byte hash.
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; uint32_t w, h; VkFormat f, view_fmt; VkDeviceSize bytes;
    uint64_t present, submission, pool; int pass, target; uint32_t level, layer; int64_t off; int raw_only; int crop[4]; VkImage shadow_image; } pdump_t;
enum { PD_MAX = 96 };
static pdump_t g_pd[PD_MAX]; static int g_npd, g_pd_state, g_pd_skip, g_pd_frames; static char g_pd_size[128], g_pd_from[32];
static int g_pd_prepass_written; // only the first eligible depth-only pass of a one-shot capture
static int g_pd_full, g_pd_effects, g_pd_shadow_reads;
static int g_pd_mrt_written, g_pd_effect_passes, g_pd_small_effect_passes, g_pd_alias_images;
static int g_pd_composition_base_written, g_pd_composition_passes;
static atomic_int g_pd_user_pending;
static int g_pd_frame_has_scene;
static nx_rs_raster g_capture_largest_scaled;
static const char *g_capture_scope_reason;
static uint32_t g_capture_scope_w, g_capture_scope_h;
static uint64_t g_capture_peak_rs_bytes;
static unsigned g_pd_scene_waited;
enum { PD_SCENE_WAIT_LIMIT = 120 };
#define VK_CAPTURE_DRIVER_ID V.driver_id
#define VK_CAPTURE_DRIVER_VERSION V.props.driverVersion
#include "gfx_vk_capture_session.inc"
#undef VK_CAPTURE_DRIVER_ID
#undef VK_CAPTURE_DRIVER_VERSION
void vk_rs_capture_replay(uint64_t ticket, uint64_t cpu_replay_ns, double recent_gpu_ms) {
    unsigned dm_rs_live_config(void);
    nx_rs_live_config cfg = nx_rs_live_unpack(dm_rs_live_config());
    const nx_rs_raster *r = &g_capture_largest_scaled;
    uint64_t bytes = vk_rs_backing_bytes();
    capture_scale_replay(ticket, (vk_capture_scale_replay_sample){
        .mode = cfg.mode, .min = cfg.min, .max = cfg.max, .target = g_rs_frame.target,
        .passes = g_rs_recorded_passes, .passes_total = g_vkst.passes,
        .logical_w = r->lw, .logical_h = r->lh, .physical_w = r->pw, .physical_h = r->ph,
        .scope_reason = g_capture_scope_reason, .backing_bytes = bytes,
        .rejected_w = g_capture_scope_w, .rejected_h = g_capture_scope_h,
        .peak_published_backing_bytes = bytes > g_capture_peak_rs_bytes ? bytes : g_capture_peak_rs_bytes,
        .renderer_available = vk_rs_live_available(), .gpu_snapshot = g_pd_state != 0,
        .cpu_replay_ns = cpu_replay_ns, .source_time_ns = tnow(), .recent_replay_gpu_ms = recent_gpu_ms,
    });
    g_capture_largest_scaled = (nx_rs_raster){0};
    g_capture_scope_reason = NULL;
    g_capture_scope_w = g_capture_scope_h = 0;
    g_capture_peak_rs_bytes = 0;
}
static uint32_t g_pd_scene_w, g_pd_scene_h;
static uint64_t g_pd_capture_id;
static int g_pd_control_written; // bit per isolated format, never a scene attachment
static uint64_t g_pd_bytes;
static uint64_t pass_dump_budget(void) {
    const char *e = getenv("DM_VK_PASSDUMP_MAX_MB");
    int mb = e && *e ? atoi(e) : 128;
    if (mb < 16) mb = 16;
    if (mb > 512) mb = 512;
    return (uint64_t)mb * 1024 * 1024;
}
static int pass_dump_limit(void) {
    const char *e = getenv("DM_VK_PASSDUMP_LIMIT");
    int n = e && *e ? atoi(e) : PD_MAX;
    return n > 0 && n < PD_MAX ? n : PD_MAX;
}   // state 0 off, 1 dumping this submission's passes, 2 waiting to write
#include "gfx_vk_input_capture.inc"
static int g_input_collect_descriptors;
// Replay-local and scoped to descriptor collection for one draw.
static int g_guest_filter_check, g_guest_source_ok, g_guest_sampler_caps, g_guest_uniform_ok;
static int g_guest_filter_bound, g_guest_sharpness_bound;
static VkImageView g_guest_sample_view;
static uint64_t g_guest_sharpen_pending, g_guest_sharpen_submitted, g_guest_temporal_submitted;
static unsigned g_guest_sharpness_pending, g_guest_sharpness_submitted;
static uint64_t g_guest_rejected_submit, g_guest_clear_revision = 1;
static struct {
    VkImage image;
    VkExtent2D extent;
} g_guest_scene;
#include "gfx_vk_surface_capture.inc"
static void pass_dump_depth(void);
static void pass_dump_depth_aspect(VkImageAspectFlags aspect);
static void texdump_flush(void);
static void pass_dump_host_barrier(VkCommandBuffer cb) {
    // Queue completion alone does not make transfer writes available to
    // the host on a zero-copy configuration with no pool-readback barrier.
    VkMemoryBarrier barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &barrier, 0, NULL, 0, NULL);
}

// Known-value depth transfer control: copied through the same Vulkan D24S8
// image->buffer operation as the scene, but never bound to game rendering.
// A working control (nonzero raw D24) with zero scene depth points upstream,
// while a zero control means the readback cannot yet be trusted as evidence.
// This diagnostic alone is opt-in and creates only an 8x8 scratch image.
static void pass_dump_depth_control(VkFormat format) {
    int d24 = format == VK_FORMAT_D24_UNORM_S8_UINT;
    int bit = d24 ? 1 : 2;
    if ((g_pd_control_written & bit) || g_pd_state != 1 ||
        g_npd >= pass_dump_limit() - g_pd_full ||
        !vk_pd_budget_allows(g_pd_bytes, 8u * 8u * 4u, pass_dump_budget())) return;
    const VkDeviceSize bytes = 8u * 8u * 4u;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0,
        VK_IMAGE_TYPE_2D, format, {8,8,1}, 1, 1,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    // vkCreateImage accepting the request does not establish device support.
    // Check the exact format, tiling and usage before attributing a transfer
    // representation mismatch to a supported Vulkan path.
    VkImageFormatProperties supported;
    VkResult r = vkGetPhysicalDeviceImageFormatProperties(V.pd, ci.format, ci.imageType,
                                                           ci.tiling, ci.usage, ci.flags, &supported);
    VkFormatProperties features = format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, ci.format);
    VKLOG("[depthcontrol] format %d optimal features %#x, requested usage %#x, image-format query %d",
          format, features.optimalTilingFeatures, ci.usage, r);
    g_pd_control_written |= bit;
    if (r != VK_SUCCESS) {
        VKLOG("[depthcontrol] SKIP: device did not report support for this depth image");
        return;
    }
    VkImage im = VK_NULL_HANDLE;
    VkDeviceMemory imem = VK_NULL_HANDLE, bm = VK_NULL_HANDLE;
    VkBuffer b = VK_NULL_HANDLE;
    void *mapped = NULL;
    if ((r = vkCreateImage(V.dev, &ci, NULL, &im)) != VK_SUCCESS) goto failed;
    VkMemoryRequirements rq;
    vkGetImageMemoryRequirements(V.dev, im, &rq);
    uint32_t mt = vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (mt == UINT32_MAX) goto failed;
    VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, mt};
    if ((r = vkAllocateMemory(V.dev, &ma, NULL, &imem)) != VK_SUCCESS ||
        (r = vkBindImageMemory(V.dev, im, imem, 0)) != VK_SUCCESS) goto failed;
    VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0,
        bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    if ((r = vkCreateBuffer(V.dev, &bc, NULL, &b)) != VK_SUCCESS) goto failed;
    vkGetBufferMemoryRequirements(V.dev, b, &rq);
    mt = vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    if (mt == UINT32_MAX) goto failed;
    ma.allocationSize = rq.size; ma.memoryTypeIndex = mt;
    if ((r = vkAllocateMemory(V.dev, &ma, NULL, &bm)) != VK_SUCCESS ||
        (r = vkBindBufferMemory(V.dev, b, bm, 0)) != VK_SUCCESS ||
        (r = vkMapMemory(V.dev, bm, 0, VK_WHOLE_SIZE, 0, &mapped)) != VK_SUCCESS) goto failed;
    VkCommandBuffer cb = vk_cmd();
    VkImageSubresourceRange region = {VK_IMAGE_ASPECT_DEPTH_BIT |
                                      (d24 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0), 0, 1, 0, 1};
    VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
        0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
        VK_QUEUE_FAMILY_IGNORED, im, region};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                         1, &barrier);
    VkClearDepthStencilValue value = {0.625f, 0x5a};
    vkCmdClearDepthStencilImage(cb, im, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &region);
    vk_img_barrier_all(cb);
    VkBufferImageCopy copy = {0,0,0,{VK_IMAGE_ASPECT_DEPTH_BIT,0,0,1},
                              {0,0,0}, {8,8,1}};
    vkCmdCopyImageToBuffer(cb, im, VK_IMAGE_LAYOUT_GENERAL, b, 1, &copy);
    pass_dump_host_barrier(cb);
    pdump_t *entry = &g_pd[g_npd++];
    *entry = (pdump_t){.b=b, .m=bm, .p=mapped, .w=8, .h=8,
        .f=format, .view_fmt=format,
        .bytes=bytes, .present=g_tex_frame, .submission=g_set_epoch, .pass=d24 ? -200 : -201,
        .target=-1, .level=0, .layer=0};
    g_pd_bytes += bytes;
    vk_defer_free_image(im, imem);
    VKLOG("[depthcontrol] isolated format %d cleared to 0.625 and copied to readback; pass %d", format, entry->pass);
    return;
failed:
    VKLOG("[depthcontrol] isolated depth validation could not allocate/memmap: result %d; no conclusion about scene depth copies", r);
    // No successful mapping can reach this allocation-failure path.
    if (b) vkDestroyBuffer(V.dev, b, NULL);
    if (bm) vkFreeMemory(V.dev, bm, NULL);
    if (im) vkDestroyImage(V.dev, im, NULL);
    if (imem) vkFreeMemory(V.dev, imem, NULL);
}
static int pass_dump_color_preview(VkFormat fmt) {
    return fmt == VK_FORMAT_R8G8B8A8_UNORM ||
           fmt == VK_FORMAT_R8G8B8A8_SRGB ||
           fmt == VK_FORMAT_R16G16B16A16_SFLOAT ||
           fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_B8G8R8A8_SRGB ||
           fmt == VK_FORMAT_B10G11R11_UFLOAT_PACK32 ||
           fmt == VK_FORMAT_R16_SFLOAT ||
           fmt == VK_FORMAT_R8_UNORM ||
           fmt == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
           fmt == VK_FORMAT_R16G16_SFLOAT;
}

static int pass_dump_image(const vkimg_t *im, VkFormat view_fmt, VkImageAspectFlags aspect,
                           uint32_t level, uint32_t layer, int pass, int target,
                           const int crop[4]) {
    int present = target == -4;
    uint64_t budget = pass_dump_budget();
    // Keep one entry and enough memory for the game's 1080p/1440p source.
    if (g_pd_full && !present) budget = budget > 16u * 1024u * 1024u ? budget - 16u * 1024u * 1024u : budget / 2;
    if (!im || im->samples != 1 || !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        im->layout != VK_IMAGE_LAYOUT_GENERAL || !(im->aspect & aspect) ||
        level >= im->levels || g_npd >= pass_dump_limit() - (g_pd_full && !present)) return 0;
    if (im->rs_backing &&
        (im->rs_backing->physical_w != im->w || im->rs_backing->physical_h != im->h)) return 0;
    uint32_t w = im->w >> level, h = im->h >> level;
    if (!w) w = 1;
    if (!h) h = 1;
    int volume = im->vtype == VK_IMAGE_VIEW_TYPE_3D;
    uint32_t layers = volume ? im->d >> level : im->layers;
    if (layer >= (layers ? layers : 1)) return 0;
    unsigned bw, bh;
    unsigned bpb = surface_block_bytes(im, aspect, &bw, &bh);
    if (!bpb && present && (im->fmt == VK_FORMAT_R8G8B8A8_UNORM || im->fmt == VK_FORMAT_R8G8B8A8_SRGB ||
        im->fmt == VK_FORMAT_B8G8R8A8_UNORM || im->fmt == VK_FORMAT_B8G8R8A8_SRGB)) bpb = 4;
    if (!bpb) return 0;
    VkDeviceSize bytes = ((VkDeviceSize)w + bw - 1) / bw * (((VkDeviceSize)h + bh - 1) / bh) * bpb;
    if (!vk_pd_budget_allows(g_pd_bytes, bytes, budget)) return 0;
    pdump_t d = {.w = w, .h = h, .f = aspect == VK_IMAGE_ASPECT_STENCIL_BIT ? VK_FORMAT_S8_UINT : im->fmt,
        .view_fmt = view_fmt, .bytes = bytes, .pass = pass, .target = target, .level = level,
        .layer = layer, .present = g_tex_frame, .submission = g_set_epoch, .pool = im->pool, .off = im->off};
    d.raw_only = aspect == VK_IMAGE_ASPECT_COLOR_BIT && !pass_dump_color_preview(im->fmt);
    if (crop) memcpy(d.crop, crop, sizeof d.crop);
    if (present && (!crop || crop[2] <= 0 || crop[3] <= 0)) {
        d.crop[0] = d.crop[1] = 0;
        d.crop[2] = (int)w;
        d.crop[3] = (int)h;
    }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, bytes,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(V.dev, &bi, NULL, &d.b) != VK_SUCCESS) return 0;
    VkMemoryRequirements rq;
    vkGetBufferMemoryRequirements(V.dev, d.b, &rq);
    uint32_t type = vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    if (type == UINT32_MAX) type = vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, type};
    if (type == UINT32_MAX || !vk_pd_budget_allows(g_pd_bytes, rq.size, budget) ||
        vkAllocateMemory(V.dev, &ai, NULL, &d.m) != VK_SUCCESS ||
        vkBindBufferMemory(V.dev, d.b, d.m, 0) != VK_SUCCESS ||
        vkMapMemory(V.dev, d.m, 0, VK_WHOLE_SIZE, 0, &d.p) != VK_SUCCESS) {
        vkDestroyBuffer(V.dev, d.b, NULL);
        if (d.m) vkFreeMemory(V.dev, d.m, NULL);
        VKLOG("[diagnostics] full image readback unavailable for pass %d target %d", pass, target);
        return 0;
    }
    VkCommandBuffer cb = vk_cmd();
    vk_img_barrier_all(cb);
    VkBufferImageCopy c = {0, 0, 0, {aspect, level, volume ? 0 : layer, 1},
        {0, 0, volume ? (int32_t)layer : 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, d.b, 1, &c);
    pass_dump_host_barrier(cb);
    g_pd[g_npd++] = d;
    g_pd_bytes += rq.size;
    return 1;
}

static int pass_dump_color(int ci) {
    if (ci < 0 || ci >= 8) return 0;
    const vkimg_t *im = P_att[ci].im;
    if (!im || !P_ca[ci].imageView || P_alias[ci] != ci ||
        P_ca[ci].storeOp != VK_ATTACHMENT_STORE_OP_STORE ||
        (!g_pd_full && !pass_dump_color_preview(im->fmt))) return 0;
    const view_t *cv = S.rt_has_cview[ci] ? &S.rt_cview[ci] : NULL;
    uint32_t lv = g_pd_full ? P_att[ci].range.baseMipLevel : cv && cv->set_levels ? cv->base_level : 0;
    uint32_t ly = g_pd_full ? P_att[ci].range.baseArrayLayer : cv && cv->set_layers ? cv->min_layer : 0;
    if (lv >= im->levels) return 0;
    uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
    if (g_pd_size[0]) {
        char wh[32]; snprintf(wh, sizeof wh, "%ux%u", w, h);
        const char *f = strstr(g_pd_size, wh); size_t len = strlen(wh);
        if (!f || (f != g_pd_size && f[-1] != ',') || (f[len] && f[len] != ',')) return 0;
    }
    return pass_dump_image(im, P_att[ci].fmt, VK_IMAGE_ASPECT_COLOR_BIT, lv, ly, g_sub_pass - 1, ci, NULL);
}

static int pass_dump_bound_depth(VkImageAspectFlags aspect) {
    const VkRenderingAttachmentInfo *att = aspect == VK_IMAGE_ASPECT_DEPTH_BIT ?
        P_ri.pDepthAttachment : P_ri.pStencilAttachment;
    if (!att || (att->storeOp != VK_ATTACHMENT_STORE_OP_STORE &&
                  att->storeOp != VK_ATTACHMENT_STORE_OP_NONE)) return 0;
    const view_t *view = S.rt_has_dview ? &S.rt_dview : NULL;
    uint32_t level = g_pd_full ? P_att[8].range.baseMipLevel : view && view->set_levels ? view->base_level : 0;
    uint32_t layer = g_pd_full ? P_att[8].range.baseArrayLayer : view && view->set_layers ? view->min_layer : 0;
    return pass_dump_image(P_att[8].im, P_att[8].fmt, aspect, level, layer, g_sub_pass - 1,
        aspect == VK_IMAGE_ASPECT_DEPTH_BIT ? -1 : -3, NULL);
}

static void pass_dump_full_attachments(void) {
    unsigned colors = 0;
    uint8_t bound[8] = {0};
    for (int i = 0; i < S.ncol && i < 8; i++) {
        if (!P_ca[i].imageView || !P_att[i].im || P_alias[i] != i) continue;
        bound[i] = 1;
        colors++;
    }
    if (!colors && !g_pd_prepass_written && g_pass_draws >= 8) {
        g_pd_prepass_written = pass_dump_bound_depth(VK_IMAGE_ASPECT_DEPTH_BIT);
        if (g_pd_prepass_written) pass_dump_bound_depth(VK_IMAGE_ASPECT_STENCIL_BIT);
    } else if (colors >= 3 && !g_pd_mrt_written && g_pass_draws >= 8) {
        for (int i = 0; i < S.ncol && i < 8; i++) g_pd_mrt_written |= pass_dump_color(i);
        if (g_pd_mrt_written) {
            g_pd_scene_w = S.pass_w;
            g_pd_scene_h = S.pass_h;
        }
    } else if (g_pd_mrt_written && colors == 1 && bound[0] && !S.daspect &&
               g_pd_scene_w && g_pd_scene_h && S.pass_w >= g_pd_scene_w && S.pass_h >= g_pd_scene_h &&
               ((!g_pd_composition_base_written && g_pass_draws == 1 && !g_pass_blended_draws &&
                 (S.pass_w > g_pd_scene_w || S.pass_h > g_pd_scene_h)) ||
                (g_pass_blended_draws >= 8 && g_pd_composition_passes < 2))) {
        // Preserve a pre-HUD composite and two substantial blended batches
        // independently of the early effect-pass quota. The existing global
        // readback budget and reserved presentation slot still apply.
        if (pass_dump_color(0)) {
            if (g_pass_blended_draws) ++g_pd_composition_passes;
            else g_pd_composition_base_written = 1;
        }
    } else if (g_pass_draws && vk_pd_effect_color(colors, S.pass_w, S.pass_h, g_pd_scene_w, g_pd_scene_h)) {
        // The 32x32 fog passes used up the full-image quota before the
        // scene composite and translucency passes in the battle capture.
        int small = !vk_pd_effect_color(1, S.pass_w, S.pass_h, g_pd_scene_w, g_pd_scene_h);
        int *passes = small ? &g_pd_small_effect_passes : &g_pd_effect_passes;
        if (*passes >= (small ? 2 : 8)) return;
        int copied = 0;
        for (int i = 0; i < S.ncol && i < 8; i++)
            if (bound[i]) copied |= pass_dump_color(i);
        *passes += copied;
    }
}

static void pass_dump_effects(void) {
    if (g_npd >= pass_dump_limit()) return;
    unsigned colors = 0;
    int first = -1;
    for (int i = 0; i < S.ncol && i < 8; i++) if (P_ca[i].imageView && P_att[i].im) {
        if (first < 0) first = i;
        colors++;
    }
    if (colors >= 3) {
        if (!g_pd_scene_w) { g_pd_scene_w = S.pass_w; g_pd_scene_h = S.pass_h; }
        return;
    }
    if (vk_pd_effect_color(colors, S.pass_w, S.pass_h, g_pd_scene_w, g_pd_scene_h)) {
        pass_dump_color(first);
        return;
    }
    if (colors || !P_da.imageView || !P_att[8].im || g_pd_shadow_reads >= 4) return;
    const vkimg_t *im = P_att[8].im;
    const view_t *v = S.rt_has_dview ? &S.rt_dview : NULL;
    unsigned level = v && v->set_levels ? v->base_level : 0;
    unsigned layer = v && v->set_layers ? v->min_layer : 0;
    for (int i = 0; i < g_npd; i++) {
        const pdump_t *d = &g_pd[i];
        if (d->target == -1 && d->pool == im->pool && d->off == im->off &&
            d->level == level && d->layer == layer) return;
    }
    int before = g_npd;
    pass_dump_depth_aspect(VK_IMAGE_ASPECT_DEPTH_BIT);
    if (g_npd != before) {
        g_pd_shadow_reads++;
        pass_dump_depth_aspect(VK_IMAGE_ASPECT_STENCIL_BIT);
    }
}
static void pass_dump_aliases(void) {
    for (unsigned i = 0; i < g_sc.alias_count; i++) {
        const surface_binding_t *b = &g_sc.aliases[i].binding;
        const vkimg_t *im = &g_sc.aliases[i].image;
        if (strcmp(g_sc.aliases[i].role, "alias-consumer") || b->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
            (uint64_t)im->w * im->h > 256u * 1024u) continue;
        int slot = 0;
        for (; slot < g_npd; slot++) {
            const pdump_t *d = &g_pd[slot];
            if (d->target == -5 && d->pool == b->pool && d->off == b->offset &&
                d->level == b->mip && d->layer == b->layer && d->view_fmt == b->view_format &&
                d->submission == b->submission && d->pass == b->pass) break;
        }
        if (slot == g_npd) {
            if (g_pd_alias_images >= 4 || !pass_dump_image(im, b->view_format, b->aspect,
                b->mip, b->layer, b->pass, -5, NULL)) continue;
            g_pd_alias_images++;
        }
        char status[32];
        snprintf(status, sizeof status, "full-image:%d", slot);
        surface_usage("alias-consumer", b, -1, -1, NULL, status);
    }
    surface_alias_flush();
}

// Full captures used to retain the first partial depth pass only. Reuse
// exactly one readback buffer per cascade layer, updating its manifest
// pass each time that layer is stored. The final copy therefore follows
// all of its draws. This runs only during an explicitly armed capture.
static void pass_dump_shadow_latest(void) {
    const vkimg_t *im=P_att[8].im;
    if (!im || !P_ri.pDepthAttachment || im->samples!=1 ||
        im->layout!=VK_IMAGE_LAYOUT_GENERAL || !(im->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !(im->usage&VK_IMAGE_USAGE_SAMPLED_BIT) || im->rs_backing) return;
    unsigned colors=0;
    for (int i=0;i<S.ncol && i<8;i++) colors+=!!P_ca[i].imageView;
    unsigned level=P_att[8].range.baseMipLevel,layer=P_att[8].range.baseArrayLayer;
    if (P_att[8].range.layerCount!=1) return;
    int d16=im->fmt==VK_FORMAT_D16_UNORM;
    int stored=P_ri.pDepthAttachment->storeOp==VK_ATTACHMENT_STORE_OP_STORE;
    int cascade=vk_pd_shadow_layer(colors,im->layers,im->w,im->h,level,layer,d16,stored);
    int receiver=vk_pd_shadow_receiver(colors,im->layers,im->w,im->h,
        g_pd_scene_w,g_pd_scene_h,level,layer,d16,stored);
    if (!cascade && !receiver) return;
    int target=cascade?-6:-7;
    int receiver_written=0;
    for (int i=0;i<g_npd;i++) {
        pdump_t *d=&g_pd[i];
        if (d->target==-7) receiver_written=1;
        if (d->target!=target || d->shadow_image!=im->img || d->present!=g_tex_frame ||
            d->level!=level || d->layer!=layer || d->w!=im->w || d->h!=im->h) continue;
        VkCommandBuffer cb=vk_cmd();
        vk_img_barrier_all(cb);
        VkBufferImageCopy copy={0,0,0,{VK_IMAGE_ASPECT_DEPTH_BIT,level,layer,1},
            {0,0,0},{im->w,im->h,1}};
        vkCmdCopyImageToBuffer(cb,im->img,VK_IMAGE_LAYOUT_GENERAL,d->b,1,&copy);
        pass_dump_host_barrier(cb);
        d->pass=g_sub_pass-1;
        d->submission=g_set_epoch;
        return;
    }
    if ((cascade && g_pd_shadow_reads>=3) || (receiver && receiver_written)) return;
    if (pass_dump_image(im,P_att[8].fmt,VK_IMAGE_ASPECT_DEPTH_BIT,level,layer,g_sub_pass-1,target,NULL)) {
        g_pd[g_npd-1].shadow_image=im->img;
        if (cascade) ++g_pd_shadow_reads;
    }
}

// Called after render-pass end. Use the existing store, range, allocation
// and present-reservation checks. Never retry a successful stage/slot.
static void pass_dump_lighting(void) {
    for (unsigned i=0; i<2 && g_sc.light_pending; ++i) {
        if (!(g_sc.light_pending&(1u<<i))) continue;
        const surface_binding_t *b=&g_sc.light_input[i].binding;
        g_sc.light_pending&=~(1u<<i);
        if (b->submission!=g_set_epoch || b->pass!=g_sub_pass-1 || !g_pass_light) continue;
        int slot=g_npd;
        if (pass_dump_image(&g_sc.light_input[i].image,b->storage_format,b->aspect,
                            b->mip,b->layer,b->pass,-8-(int)i,NULL)) {
            char status[32];
            snprintf(status,sizeof status,"full-image:%d",slot);
            surface_usage("lighting-input",b,-1,-1,NULL,status);
            g_sc.light_done|=1u<<i;
        }
    }
    uint64_t pending=g_pass_light & ~g_pd_light_done;
    for (unsigned stage=0; pending; stage+=8, pending>>=8) {
        for (unsigned i=0; i<8 && i<(unsigned)S.ncol; ++i) {
            if ((pending & (1u<<i)) && pass_dump_color(i))
                g_pd_light_done |= UINT64_C(1)<<(stage+i);
        }
    }
}

static void pass_dump(void) {
    if (g_pd_state == 1 && g_pd_full && g_sc.metadata_only) {
        surface_alias_flush();
        surface_pass();
        return;
    }
    texdump_flush();
    if (g_pd_state != 1) return;
    if (g_pd_full) {
        pass_dump_depth_control(VK_FORMAT_D24_UNORM_S8_UINT);
        pass_dump_depth_control(VK_FORMAT_D32_SFLOAT);
        pass_dump_aliases();
        surface_pass();
        pass_dump_shadow_latest();
        pass_dump_lighting();
        pass_dump_full_attachments();
        return;
    }
    // The first two passes in the S25 FE report contained 1 and 0 draws,
    // yet consumed 12 of the 16 capture slots. This optional filter
    // prioritizes actual geometry, and is off during normal gameplay.
    { const char *md = getenv("DM_VK_PASSDUMP_MIN_DRAWS");
      int minimum = md && *md ? atoi(md) : 0;
      if (minimum > 0 && !vk_pd_pass_has_draws(g_pass_draws, (unsigned)minimum)) return; }
    if (g_sub_pass - 1 < g_pd_skip) return;
    if (g_pd_effects) { pass_dump_effects(); return; }
    { const char *ctrl = getenv("DM_VK_PASSDUMP_DEPTH_CONTROL");
      if (ctrl && atoi(ctrl)) pass_dump_depth_control(VK_FORMAT_D24_UNORM_S8_UINT); }
    // A field/battle frame's early 91-draw depth prepass was never captured:
    // DM_VK_PASSDUMP_MIN_COLORS=2 filtered it out. Snapshot precisely the
    // first depth-only pass with real draws, before the MRTs run, so we can
    // separate a failed prepass from later depth loss. This is opt-in only.
    { const char *dp = getenv("DM_VK_PASSDUMP_DEPTH_PREPASS");
      const char *md = getenv("DM_VK_PASSDUMP_MIN_DRAWS");
      unsigned min = md && atoi(md) > 0 ? (unsigned)atoi(md) : 1;
      if (dp && atoi(dp) &&
          vk_pd_depth_prepass_eligible((unsigned)S.ncol,
              (S.daspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0,
              g_pass_draws, min, g_pd_prepass_written)) {
          int before = g_npd;
          pass_dump_depth_aspect(VK_IMAGE_ASPECT_DEPTH_BIT);
          if (g_npd > before) {
              g_pd_prepass_written = 1;
              VKLOG("[depthtrace] captured first geometry depth-only pass %d (%llu draws, fmt %d) before any MRT color pass",
                    g_sub_pass - 1, (unsigned long long)g_pass_draws, S.dfmt);
          }
      }
    }
    { const char *pp = getenv("DM_VK_PASSDUMP_PASS");
      if (pp && *pp) {
          int hit = 0;
          for (const char *q = pp; *q;) { char *e; long v = strtol(q, &e, 10);
              if (e == q) break; if (v == g_sub_pass - 1) hit = 1; q = *e ? e + 1 : e; }
          if (!hit) return;
      } }
    { const char *pf = getenv("DM_VK_PASSDUMP_FMT"); int a, b;
      if (pf && sscanf(pf, "%d/%d", &a, &b) == 2 && ((int)S.cfmt[0] != a || (int)S.cfmt[1] != b)) return; }
    { const char *mc = getenv("DM_VK_PASSDUMP_MIN_COLORS");
      int need = mc ? atoi(mc) : 0, have = 0;
      if (need > 0) { for (int i = 0; i < S.ncol && i < 8; i++) if (S.rt_has_col[i]) have++;
          if (have < need) return; } }
    if (g_pd_from[0]) { char wh[32]; snprintf(wh, sizeof wh, "%ux%u", S.pass_w, S.pass_h);
        if (strcmp(wh, g_pd_from)) return; g_pd_from[0] = 0; }
    if (g_npd >= pass_dump_limit()) return;
    uint8_t enabled[8] = {0}, slots[8] = {0};
    for (int i = 0; i < S.ncol && i < 8; i++) enabled[i] = !!S.rt_has_col[i];
    const char *all = getenv("DM_VK_PASSDUMP_ALL_COLORS");
    const char *pt = getenv("DM_VK_PASSDUMP_TARGET");
    int selected = pt && *pt ? atoi(pt) : -1;
    unsigned n = vk_pd_select_colors(enabled, S.ncol > 0 ? (unsigned)S.ncol : 0,
        selected, all && atoi(all), (unsigned)(pass_dump_limit() - g_npd), slots);
    int copied = 0;
    for (unsigned i = 0; i < n; i++) copied |= pass_dump_color(slots[i]);
    const char *dd = getenv("DM_VK_PASSDUMP_DEPTH");
    if (!g_pd_size[0] || (copied && dd && atoi(dd))) pass_dump_depth();
}
static void texdump_flush(void) {   // DM_VK_TEXDUMP: outside a render pass (pass_dump runs after its end)
    vkimg_t *im = g_td_im; if (!im || g_pd_state != 1) return; g_td_im = NULL; g_td_done = 1;
    VkFormatProperties fp = format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, im->fmt);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) { VKLOG("texdump: format %d cannot be blitted", im->fmt); return; }
    const char *tl = getenv("DM_VK_TEXDUMP_LEVEL"); uint32_t lv = tl && *tl ? (uint32_t)atoi(tl) : 0; if (lv >= im->levels) lv = im->levels - 1;   // =n: that mip level instead of level 0
    uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    for (uint32_t ly = 0; ly < im->layers && ly < 6 && g_npd < pass_dump_limit(); ly++) {
        VkDeviceSize dump_bytes = (VkDeviceSize)w * h * 8;
        if (!vk_pd_budget_allows(g_pd_bytes, dump_bytes, pass_dump_budget())) break;
        VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
        VkImage ti; VKCHK(vkCreateImage(V.dev, &ic, NULL, &ti)); VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, ti, &rq);
        VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        VkDeviceMemory tm; VKCHK(vkAllocateMemory(V.dev, &ma, NULL, &tm)); VKCHK(vkBindImageMemory(V.dev, ti, tm, 0));
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, ti, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkImageBlit r = {{VK_IMAGE_ASPECT_COLOR_BIT, lv, ly, 1}, {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}}};
        vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, ti, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST); vk_img_barrier_all(cb);
        pdump_t *d = &g_pd[g_npd++]; *d = (pdump_t){.w = w, .h = h, .f = VK_FORMAT_R16G16B16A16_SFLOAT,
            .view_fmt = im->fmt, .bytes = dump_bytes, .pass = -100 - (int)ly,
            .present = g_tex_frame, .submission = g_set_epoch, .target = -2, .level = lv, .layer = ly, .pool = im->pool, .off = im->off};
        g_pd_bytes += dump_bytes;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (VkDeviceSize)w * h * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &d->b)); vkGetBufferMemoryRequirements(V.dev, d->b, &rq);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0)};
        VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &d->m)); VKCHK(vkBindBufferMemory(V.dev, d->b, d->m, 0)); VKCHK(vkMapMemory(V.dev, d->m, 0, VK_WHOLE_SIZE, 0, &d->p));
        VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, ti, VK_IMAGE_LAYOUT_GENERAL, d->b, 1, &c); pass_dump_host_barrier(cb);
        vk_defer_free_image(ti, tm);
    }
    VKLOG("texdump: %ux%u fmt %d layers %u levels %u (level %u dumped) at pool %#llx+%#llx: dumps with pass -100 - layer", im->w, im->h, im->fmt, im->layers, im->levels, lv, (unsigned long long)im->pool, (unsigned long long)im->off);
}
static void pass_dump_depth_aspect(VkImageAspectFlags aspect) {
    if (g_pd_state == 1 && !(g_pd_full && g_sc.metadata_only)) pass_dump_bound_depth(aspect);
}
static void pass_dump_depth(void) {
    pass_dump_depth_aspect(VK_IMAGE_ASPECT_DEPTH_BIT);
    const char *e = getenv("DM_VK_PASSDUMP_STENCIL");
    if (e && atoi(e)) pass_dump_depth_aspect(VK_IMAGE_ASPECT_STENCIL_BIT);
}
static inline float half2f(uint16_t h) { uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023, f;
    if (!e) { if (!m) f = s; else { e = 1; while (!(m & 1024)) { m <<= 1; e--; } m &= 1023; f = s | ((e + 112) << 23) | (m << 13); } } else if (e == 31) f = s | 0x7f800000 | (m << 13); else f = s | ((e + 112) << 23) | (m << 13);
    float r; memcpy(&r, &f, 4); return r; }
static void pass_dump_retire_stopped(uint64_t done_fence, uint64_t *capture_fence) {
    // Present follows replay submission. Keep readback allocations until
    // that work retires, even while Java is writing the archive.
    if (g_pd_state == 1) {
        g_pd_state = 2;
        *capture_fence = mtl_last_fence();
    }
    if (done_fence < *capture_fence) return;
    for (int i = 0; i < g_npd; i++) {
        vkDestroyBuffer(V.dev, g_pd[i].b, NULL);
        vkFreeMemory(V.dev, g_pd[i].m, NULL);
    }
    input_capture_free();
    g_input_capture = 0;
    g_input_count = g_input_pending = 0;
    surface_capture_abort();
    capture_finish_slot(); // stopped slots have no completion marker
    g_pd_full = 0;
    g_npd = 0; g_pd_bytes = 0; g_pd_state = 0;
}

// Only retired readbacks are passed here. No guest image, replay state or
// queue ownership is transferred. The batch owns its mapped Vulkan buffers
// until it has written the raw bytes/previews and destroyed them.
static int pass_dump_write_images(const char *root,pdump_t *images,int count,int raw,int float_depth) {
    char manifest[1024], manifest_tmp[1050];
    snprintf(manifest, sizeof manifest, "%s/pass_dump_manifest.tsv", root ? root : ".");
    snprintf(manifest_tmp, sizeof manifest_tmp, "%s.tmp", manifest);
    FILE *mf = count ? fopen(manifest_tmp, "w") : NULL;
    int ok = !count || mf != NULL;
    if (mf) fputs("dump\tpresent\tpass\ttarget\tlevel\tlayer\twidth\theight\tstorage_format\tview_format\tbytes\tpool\toffset\traw_hash\tpreview\tsubmission\tcrop_x\tcrop_y\tcrop_width\tcrop_height\n", mf);
    for (int i = 0; i < count; i++) {
        pdump_t *d = &images[i]; char path[1024]; snprintf(path, sizeof path, "%s/pass_%02d.ppm", root ? root : ".", i);
        char sidecar[1050];
        unlink(path);
        snprintf(sidecar, sizeof sidecar, "%s.f32", path);
        unlink(sidecar); // the same slot may have previously contained depth or velocity
        snprintf(sidecar, sizeof sidecar, "%s/pass_%02d.raw", root ? root : ".", i);
        unlink(sidecar);
        // done_fence covers this buffer's transfer write; HOST_CACHED does not imply HOST_COHERENT.
        VkMappedMemoryRange inv = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, d->m, 0, VK_WHOLE_SIZE};
        if (vkInvalidateMappedMemoryRanges(V.dev, 1, &inv) != VK_SUCCESS) {
            VKLOG("[diagnostics] readback unavailable for pass %d target %d", d->pass, d->target);
            ok = 0;
            goto release_dump;
        }
        if (d->pass == -200 && d->w == 8 && d->h == 8 && d->bytes == 256) {
            const uint32_t expected = 0x9fffffu; // Vulkan D24 image-to-buffer: low24 UNORM
            unsigned packed = vk_pd_d24_matches((const uint32_t *)d->p, 64,
                                                   expected, 1);
            unsigned floats = vk_pd_d24_float_matches((const uint32_t *)d->p, 64, 0.625f);
            VKLOG("[depthcontrol] RESULT: valid packed D24 %u/64, nonconforming float32 0.625 %u/64, first raw word 0x%08x; %s",
                  packed, floats, ((const uint32_t *)d->p)[0],
                  packed == 64 ? "PASS: Vulkan D24 copy representation" :
                  floats == 64 ? "CONFIRMED DRIVER COPY FORMAT MISMATCH: numeric depth correct, D24 bytes are float32" :
                  "FAIL: unexpected D24 buffer contents");
        }
        if (d->pass == -201 && d->bytes == 256) {
            unsigned floats = vk_pd_d24_float_matches((const uint32_t *)d->p, 64, 0.625f);
            VKLOG("[depthcontrol] D32F RESULT: float32 0.625 %u/64, first raw word 0x%08x",
                  floats, ((const uint32_t *)d->p)[0]);
        }
        uint64_t raw_hash = vk_pd_hash(d->p, (size_t)d->bytes);
        VKLOG("pass dump %02d: present %llu pass %d target %d mip %u layer %u %ux%u storage/view formats %d/%d pool %#llx+%lld bytes %llu raw FNV1a64 %016llx",
            i, (unsigned long long)d->present, d->pass, d->target, d->level, d->layer, d->w, d->h,
            d->f, d->view_fmt, (unsigned long long)d->pool, (long long)d->off,
            (unsigned long long)d->bytes, (unsigned long long)raw_hash);
        if (mf) {
            char preview[24] = "";
            if (!d->raw_only) snprintf(preview, sizeof preview, "pass_%02d.ppm", i);
            fprintf(mf, "%d\t%llu\t%d\t%d\t%u\t%u\t%u\t%u\t%d\t%d\t%llu\t%llx\t%lld\t%016llx\t%s\t%llu\t%d\t%d\t%d\t%d\n",
                i, (unsigned long long)d->present, d->pass, d->target, d->level, d->layer, d->w, d->h,
                d->f, d->view_fmt, (unsigned long long)d->bytes, (unsigned long long)d->pool,
                (long long)d->off, (unsigned long long)raw_hash, preview, (unsigned long long)d->submission,
                d->crop[0], d->crop[1], d->crop[2], d->crop[3]);
        }
        { if (d->raw_only || raw) { char rp[1100]; snprintf(rp, sizeof rp, "%s/pass_%02d.raw", root ? root : ".", i);
              FILE *rf = fopen(rp, "wb"); if (rf) { if (fwrite(d->p, 1, (size_t)d->bytes, rf) != (size_t)d->bytes) ok = 0; if (fclose(rf)) ok = 0; } else ok = 0; } }
        if (d->raw_only) { unlink(path); goto release_dump; }
        VKLOG("pass dump %02d is the submission's pass %d (present %llu)", i, d->pass, (unsigned long long)d->present);
        FILE *f = fopen(path, "wb"); if (!f) goto release_dump; fprintf(f, "P6\n%u %u\n255\n", d->w, d->h);
        uint8_t *row = malloc((size_t)d->w * 3);
        if (!row) { fclose(f); unlink(path); goto release_dump; }
        uint64_t bad = 0; float mx = 0, mn = 0; double sum = 0;
        if (d->f == VK_FORMAT_D24_UNORM_S8_UINT || d->f == VK_FORMAT_D32_SFLOAT || d->f == VK_FORMAT_D32_SFLOAT_S8_UINT || d->f == VK_FORMAT_D16_UNORM || d->f == VK_FORMAT_X8_D24_UNORM_PACK32) {
            size_t np = (size_t)d->w * d->h; float lo = 1e30f, hi = -1e30f; float *v = malloc(np * sizeof *v);
            if (!v) { free(row); fclose(f); unlink(path); goto release_dump; }
            for (size_t k = 0; k < np; k++) { float x;
                if (d->f == VK_FORMAT_D16_UNORM) x = ((const uint16_t *)d->p)[k] / 65535.f;
                else if (d->f == VK_FORMAT_D32_SFLOAT || d->f == VK_FORMAT_D32_SFLOAT_S8_UINT) memcpy(&x, (const uint8_t *)d->p + 4 * k, 4);
                else {
                    if (d->f == VK_FORMAT_D24_UNORM_S8_UINT && float_depth)
                        memcpy(&x, (const uint8_t *)d->p + 4 * k, 4);
                    else
                        x = (((const uint32_t *)d->p)[k] & 0xffffff) / 16777215.f;
                }
                v[k] = x; if (x < lo) lo = x; if (x > hi) hi = x; }
            for (uint32_t y = 0; y < d->h; y++) { for (uint32_t x = 0; x < d->w; x++) { float t = hi > lo ? (v[(size_t)y * d->w + x] - lo) / (hi - lo) : 0; row[3 * x] = row[3 * x + 1] = row[3 * x + 2] = (uint8_t)(t * 255); } fwrite(row, 1, (size_t)d->w * 3, f); }
            { char rp[1100]; snprintf(rp, sizeof rp, "%s.f32", path); FILE *rf = fopen(rp, "wb"); if (rf) { fwrite(v, sizeof *v, np, rf); fclose(rf); } }   // the values themselves
            free(v); free(row); fclose(f); VKLOG("pass dump %02d: depth %ux%u format %d, values %.6f .. %.9g → %s", i, d->w, d->h, d->f, lo, hi, path);
            vkDestroyBuffer(V.dev, d->b, NULL); vkFreeMemory(V.dev, d->m, NULL); continue;
        }
        if (d->f == VK_FORMAT_R16G16_SFLOAT) {   // signed two-channel fields (velocities): red and green around grey, 1/16 a step; the values themselves in .f32 (r, g a texel)
            size_t np = (size_t)d->w * d->h; float *v = malloc(np * 2 * sizeof *v), lo = 0, hi = 0; uint64_t nz = 0;
            if (!v) { free(row); fclose(f); unlink(path); goto release_dump; }
            for (size_t k = 0; k < np * 2; k++) { v[k] = half2f(((const uint16_t *)d->p)[k]); if (v[k] < lo) lo = v[k]; if (v[k] > hi) hi = v[k]; }
            for (uint32_t y = 0; y < d->h; y++) { for (uint32_t x = 0; x < d->w; x++) { const float *t = v + 2 * ((size_t)y * d->w + x); int on = t[0] != 0 || t[1] != 0; nz += on;
                for (int c = 0; c < 2; c++) { float q = 128 + t[c] * 16; row[3 * x + c] = (uint8_t)(q < 0 ? 0 : q > 255 ? 255 : q); } row[3 * x + 2] = on ? 255 : 128; }
                fwrite(row, 1, (size_t)d->w * 3, f); }
            { char rp[1100]; snprintf(rp, sizeof rp, "%s.f32", path); FILE *rf = fopen(rp, "wb"); if (rf) { fwrite(v, sizeof *v, np * 2, rf); fclose(rf); } }
            free(v); free(row); fclose(f); VKLOG("pass dump %02d: %ux%u RG16F, values %.3f .. %.3f, nonzero texels %llu → %s", i, d->w, d->h, lo, hi, (unsigned long long)nz, path);
            vkDestroyBuffer(V.dev, d->b, NULL); vkFreeMemory(V.dev, d->m, NULL); continue;
        }
        for (uint32_t y = 0; y < d->h; y++) { for (uint32_t x = 0; x < d->w; x++) {
            if (d->f == VK_FORMAT_R16G16B16A16_SFLOAT || d->f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || d->f == VK_FORMAT_R16_SFLOAT) { float v3[3];
                if (d->f == VK_FORMAT_R16G16B16A16_SFLOAT) { const uint16_t *p = (const uint16_t *)d->p + ((size_t)y * d->w + x) * 4; for (int c = 0; c < 3; c++) v3[c] = half2f(p[c]); }
                else if (d->f == VK_FORMAT_R16_SFLOAT) v3[0] = v3[1] = v3[2] = half2f(((const uint16_t *)d->p)[(size_t)y * d->w + x]);
                else { uint32_t w = ((const uint32_t *)d->p)[(size_t)y * d->w + x];   // 11-bit and 10-bit floats: a half's exponent and top mantissa bits
                    v3[0] = half2f((uint16_t)((w & 0x7ff) << 4)); v3[1] = half2f((uint16_t)((w >> 11 & 0x7ff) << 4)); v3[2] = half2f((uint16_t)((w >> 22 & 0x3ff) << 5)); }
                for (int c = 0; c < 3; c++) { float v = v3[c]; if (v != v || v > 65000.f || v < -65000.f) { bad++; v = 1; } if (v > mx) mx = v; if (v < mn) mn = v; sum += v; row[3 * x + c] = (uint8_t)(v <= 0 ? 0 : v >= 1 ? 255 : v * 255 + .5f); } }
            else if (d->f == VK_FORMAT_R8_UNORM || d->f == VK_FORMAT_S8_UINT) row[3 * x] = row[3 * x + 1] = row[3 * x + 2] = ((const uint8_t *)d->p)[(size_t)y * d->w + x];
            else if (d->f == VK_FORMAT_A2B10G10R10_UNORM_PACK32) { uint32_t w = ((const uint32_t *)d->p)[(size_t)y * d->w + x]; for (int c = 0; c < 3; c++) row[3 * x + c] = (uint8_t)((w >> (10 * c) & 0x3ff) >> 2); }
            else { const uint8_t *p = (const uint8_t *)d->p + ((size_t)y * d->w + x) * 4; int bgr = d->f == VK_FORMAT_B8G8R8A8_UNORM || d->f == VK_FORMAT_B8G8R8A8_SRGB; row[3 * x] = p[bgr ? 2 : 0]; row[3 * x + 1] = p[1]; row[3 * x + 2] = p[bgr ? 0 : 2]; } }
            fwrite(row, 1, (size_t)d->w * 3, f); }
        free(row); fclose(f);
        VKLOG("pass dump %02d: %ux%u format %d → %s%s", i, d->w, d->h, d->f, path, d->f == VK_FORMAT_R16G16B16A16_SFLOAT ? "" : "");
        if (d->f == VK_FORMAT_R16G16B16A16_SFLOAT || d->f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || d->f == VK_FORMAT_R16_SFLOAT) VKLOG("   NaN/inf channels %llu, finite values %.3f .. %.3f, mean %.5f", (unsigned long long)bad, mn, mx, sum / (3.0 * d->w * d->h));
        if (d->f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && d->w * d->h <= 4) { char t[200]; int k = 0;   // a tiny target (an exposure value): every texel
            for (uint32_t q = 0; q < d->w * d->h; q++) { uint32_t w = ((const uint32_t *)d->p)[q];
                k += snprintf(t + k, sizeof t - k, " (%g %g %g)", half2f((uint16_t)((w & 0x7ff) << 4)), half2f((uint16_t)((w >> 11 & 0x7ff) << 4)), half2f((uint16_t)((w >> 22 & 0x3ff) << 5))); }
            VKLOG("   texels:%s", t); }
release_dump:
        vkDestroyBuffer(V.dev, d->b, NULL); vkFreeMemory(V.dev, d->m, NULL);
    }
    if (mf) {
        if (ferror(mf)) ok = 0;
        if (fclose(mf) != 0) ok = 0;
        if (!ok || rename(manifest_tmp, manifest) != 0) { unlink(manifest_tmp); ok = 0; }
    }
    return ok;
}
typedef struct {
    char root[896];
    int count,raw,float_depth;
    pdump_t images[PD_MAX];
} pass_dump_write_batch;
static void *pass_dump_write_main(void *arg) {
    extern void crash_thread_init(void);
    crash_thread_init();
    pass_dump_write_batch *b=arg;
    int ok=pass_dump_write_images(b->root,b->images,b->count,b->raw,b->float_depth);
    free(b);
    pthread_mutex_lock(&g_capture_lock);
    capture_end_write(ok);
    pthread_mutex_unlock(&g_capture_lock);
    if (!ok) VKLOG("[diagnostics] snapshot image write failed; slot not published");
    return NULL;
}
static int pass_dump_queue_images(int raw,int float_depth) {
    pass_dump_write_batch *b=calloc(1,sizeof *b);
    if (!b) return 0;
    if (!capture_begin_write()) { free(b); return 0; }
    snprintf(b->root,sizeof b->root,"%s",g_capture_slot);
    b->count=g_npd;b->raw=raw;b->float_depth=float_depth;
    memcpy(b->images,g_pd,(size_t)g_npd*sizeof *g_pd);
    pthread_t worker;
    if (pthread_create(&worker,NULL,pass_dump_write_main,b)) {
        g_capture_writing=0;
        free(b);
        return 0;
    }
    pthread_detach(worker);
    return 1;
}

static void pass_dump_poll_locked(uint64_t done_fence, vkimg_t *present, const int crop[4], uint64_t ticket) {   // gfx_vk_present.c, every present: start on the switch, write once the GPU finished
    static uint64_t capture_fence;
    int had_scene = g_pd_frame_has_scene;
    g_pd_frame_has_scene = 0;
    int level=atomic_load(&g_pd_user_pending);
    int recording=level==CAPTURE_SNAPSHOTS;
    // The worker owns this slot and its readbacks. Do not retire or reuse it.
    if (g_capture_rolling_dump && !recording && g_capture_writing) return;
    if (g_capture_rolling_dump && !recording) {
        pass_dump_retire_stopped(done_fence, &capture_fence);
        return;
    }
    if (g_capture_exporting) return;
    if (capture_level_timeline(level) && g_capture_timeline)
        fprintf(g_capture_timeline, "%llu\t%llu\t%llu\t%llu\t%llu\t%d\n",
                (unsigned long long)g_tex_frame, (unsigned long long)g_set_epoch,
                (unsigned long long)g_vkst.draws, (unsigned long long)g_vkst.passes,
                (unsigned long long)g_vkst.dispatches, had_scene);
    if (g_capture_writing) return; // keep timeline coverage while the writer runs
    const char *e = getenv("DM_VK_PASSDUMP");
    if (g_pd_state == 0 && !recording && e && atoi(e) > 1) {
        char n[16];
        snprintf(n, sizeof n, "%d", atoi(e) - 1);
        setenv("DM_VK_PASSDUMP", n, 1);
        return;
    }
    if (g_pd_state == 0 && (recording || (e && atoi(e)))) {
        if (recording) {
            if (g_capture_delay > 0) { g_capture_delay--; return; }
            if (g_tex_frame < g_capture_next_present) return;
            if (!g_capture_next_present &&
                vk_pd_wait_for_scene(&g_pd_scene_waited, PD_SCENE_WAIT_LIMIT, had_scene)) return;
            if (!g_capture_next_present) {
                char start[32];
                snprintf(start, sizeof start, "%llu", (unsigned long long)(g_tex_frame + 1));
                setenv("DM_VK_LIST_AT", start, 1);
                setenv("DM_VK_INDIRECT_LOG_AT", start, 1);
            }
            g_capture_next_present = g_tex_frame + CAPTURE_INTERVAL;
            if (!capture_start_slot()) {
                VKLOG("[diagnostics] could not open rolling capture slot; stopping capture");
                capture_stop_locked();
                return;
            }
        }
        const char *sk = getenv("DM_VK_PASSDUMP_SKIP");
        g_pd_skip = sk && !strchr(sk, 'x') ? atoi(sk) : 0;
        snprintf(g_pd_from, sizeof g_pd_from, "%s", sk && strchr(sk, 'x') ? sk : "");
        const char *sz = getenv("DM_VK_PASSDUMP_SIZE"); snprintf(g_pd_size, sizeof g_pd_size, "%s", sz && strcmp(sz, "0") ? sz : "");
        { const char *td = getenv("DM_VK_TEXDUMP"); const char *pl = td ? strchr(td, '+') : NULL; g_td_pool = pl ? strtoull(td, NULL, 16) : 0; g_td_off = pl ? strtoll(pl + 1, NULL, 16) : -1; g_td_im = NULL; g_td_done = 0; }
        const char *fr = getenv("DM_VK_PASSDUMP_FRAMES"); g_pd_frames = fr && atoi(fr) > 1 ? atoi(fr) : 1;
        g_pd_state = 1; g_npd = 0; g_pd_bytes = 0;
        const char *full = getenv("DM_VK_PASSDUMP_FULL");
        g_pd_full = recording || (full && atoi(full));
        if (g_pd_full) { g_pd_frames = 1; surface_capture_arm(); }
        const char *effects = getenv("DM_VK_PASSDUMP_EFFECTS");
        g_pd_effects = effects && atoi(effects);
        g_pd_scene_w = g_pd_scene_h = 0;
        g_pd_capture_id++;
        g_pd_light_done = 0;
        g_pd_shadow_reads = 0;
        g_pd_mrt_written = g_pd_effect_passes = g_pd_small_effect_passes = g_pd_alias_images = 0;
        g_pd_prepass_written = 0; g_pd_control_written = 0;
        g_pd_composition_base_written = g_pd_composition_passes = 0;
        if (!(g_pd_full && g_sc.metadata_only)) input_capture_arm();
        setenv("DM_VK_PASSDUMP", "0", 1);
        unsetenv("DM_VK_PASSDUMP_FULL");
        VKLOG("pass dump: next submission from pass %d, limit %d images, %llu MB raw readback",
            g_pd_skip, pass_dump_limit(), (unsigned long long)(pass_dump_budget() / 1048576)); return; }
    if (g_pd_state == 1 && (g_npd || g_input_count) && --g_pd_frames > 0 && g_npd < pass_dump_limit() - 1) return;   // DM_VK_PASSDUMP_FRAMES=N: N presents in a row (with DM_VK_PASSDUMP_SIZE)
    if (g_pd_state == 1 && (g_pd_full || g_npd || g_input_count)) {
        if (g_pd_full) {
            VKLOG("[diagnostics] captured present %llu: depth geometry %d, full prepass %d, full MRT %d, indexed inputs %u",
                  (unsigned long long)g_tex_frame, had_scene, g_pd_prepass_written,
                  g_pd_mrt_written, (unsigned)g_input_count);
            VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            surface_binding_t binding = surface_binding(present, present ? present->full : VK_NULL_HANDLE,
                present ? present->fmt : VK_FORMAT_UNDEFINED, range, -1, -1, 0);
            surface_present_identity(&binding, crop, ticket);
            int captured = 0;
            if (!g_sc.metadata_only && present && present->layout == VK_IMAGE_LAYOUT_GENERAL) {
                uint64_t mtl_sub_commit(void);
                int slot = g_npd;
                uint64_t submission = g_set_epoch;
                vk_sub_resume();
                if (vk_sub_open()) captured = pass_dump_image(present, present->fmt, VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, -202, -4, crop);
                if (captured) g_pd[slot].submission = submission;
                mtl_sub_commit();
            }
            surface_usage("presentation-source", &binding, -1, -1, NULL,
                          captured ? "full-image" : !present ? "unresolved" :
                          g_sc.metadata_only ? "metadata" : "full-image-unavailable");
        }
        g_pd_state = 2;
        capture_fence = mtl_last_fence() + !g_pd_full;
        return;
    }
    if (g_pd_state != 2 || done_fence < capture_fence) return;
    input_capture_write();

    // Small input/tile reports still belong to replay. The expensive full
    // image conversion and disk writes move to a worker after GPU retirement.
    const char *raw_env=getenv("DM_VK_PASSDUMP_RAW"), *depth_env=getenv("DM_VK_D24_FLOAT_COPY");
    int raw=raw_env&&atoi(raw_env), float_depth=depth_env&&atoi(depth_env);
    if (g_pd_full) surface_capture_write();
    int queued=g_capture_rolling_dump && pass_dump_queue_images(raw,float_depth);
    if (!queued) {
        int ok=pass_dump_write_images(vk_pass_dump_root(),g_pd,g_npd,raw,float_depth);
        if (g_capture_rolling_dump) {
            if (ok) capture_finish_slot();
            else g_capture_rolling_dump=0;
        }
    }
    g_pd_full = 0;
    g_npd = 0; g_pd_bytes = 0; g_pd_state = 0;
}
void vk_pass_dump_poll(uint64_t done, vkimg_t *present, const int crop[4], uint64_t ticket) {
    pthread_mutex_lock(&g_capture_lock);
    pass_dump_poll_locked(done, present, crop, ticket);
    pthread_mutex_unlock(&g_capture_lock);
}
// DM_VK_CRUMBS=1 (start-up), for a device lost (a GPU hang): every pass end and dispatch writes {submission, pass} into host-visible memory after a full barrier, and the host
// keeps the shaders each pass drew with; when the device is lost (vk_crumbs_report), the last work the GPU finished and the passes after it are logged
static int g_crumbs = -1; static VkBuffer g_crumb_buf; static volatile uint32_t *g_crumb;
typedef struct { uint32_t sub; int pass, n; uint64_t k[8][3]; } crumb_t; static crumb_t g_cring[512]; static unsigned g_cn;
static int crumbs_on(void) {
    if (g_crumbs < 0) { const char *e = getenv("DM_VK_CRUMBS"); g_crumbs = e && atoi(e);
        if (g_crumbs) { VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 256, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
            VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &g_crumb_buf)); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, g_crumb_buf, &rq);
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
            VkDeviceMemory m; VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, g_crumb_buf, m, 0)); void *p; VKCHK(vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)); g_crumb = p; g_crumb[0] = 0; } }
    return g_crumbs;
}
static crumb_t *crumb_cur(void) { crumb_t *c = &g_cring[(g_cn ? g_cn - 1 : 0) % 512]; uint32_t sub = (uint32_t)mtl_last_fence() + 1;
    if (!g_cn || c->sub != sub || c->pass != g_sub_pass - 1) { c = &g_cring[g_cn++ % 512]; memset(c, 0, sizeof *c); c->sub = sub; c->pass = g_sub_pass - 1; } return c; }
static void crumb_draw(uint64_t a, uint64_t b, uint64_t c3) { if (!crumbs_on()) return; crumb_t *c = crumb_cur();
    for (int i = 0; i < c->n; i++) if (c->k[i][0] == a && c->k[i][1] == b && c->k[i][2] == c3) return; if (c->n < 8) { c->k[c->n][0] = a; c->k[c->n][1] = b; c->k[c->n][2] = c3; c->n++; } }
static void crumb_mark(int dispatch) { if (!crumbs_on()) return; VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    vkCmdFillBuffer(cb, g_crumb_buf, 0, 4, ((uint32_t)(mtl_last_fence() + 1) & 0xffff) << 16 | (dispatch ? 0x8000u : 0) | ((uint32_t)(g_sub_pass - 1) & 0x7fff)); }
void vk_crumbs_report(void) {
    if (g_crumbs <= 0 || !g_crumb) return;
    uint32_t v = g_crumb[0], sub = v >> 16, pass = v & 0x7fff;
    VKLOG("[crumbs] the GPU last finished submission %u (low 16 bits) %s %u", sub, v & 0x8000 ? "a dispatch after pass" : "pass", pass);
    int shown = 0;
    for (unsigned i = g_cn > 512 ? g_cn - 512 : 0; i < g_cn && shown < 12; i++) { crumb_t *c = &g_cring[i % 512];
        if ((c->sub & 0xffff) < sub || ((c->sub & 0xffff) == sub && c->pass <= (int)pass)) continue;
        shown++; VKLOG("[crumbs] then submission %u pass %d:", c->sub, c->pass);
        for (int k = 0; k < c->n; k++) VKLOG("[crumbs]   shaders %016llx %016llx %016llx", (unsigned long long)c->k[k][0], (unsigned long long)c->k[k][1], (unsigned long long)c->k[k][2]); }
}
void vk_prof_end(void) {
    if (!g_prof_on || !g_prof_t0) return;
    extern uint64_t g_pkg_ns, g_pkg_n; uint64_t tot = tick() - g_prof_t0; g_prof_t0 = 0;
    if (tot < 40000000ull) return;
    double ms = 1e-6; uint64_t known = g_prof_ns[0] + g_prof_ns[1] + g_prof_ns[2] + g_prof_ns[3] + g_prof_ns[4] + g_prof_ns[5] + g_prof_ns[6] + g_prof_ns[7];
    VKLOG("slow replay (present %llu): %.1f ms; pipelines built here %llu in %.1f ms, textures %.1f ms (%llu packaged uploads, %.1f ms of it), pools sync %.1f ms, shader modules %.1f ms, pipeline binds %.1f ms, descriptor sets %.1f ms, cuts %.1f ms, compute pipelines %.1f ms, other %.1f ms",
          (unsigned long long)g_tex_frame, tot * ms, (unsigned long long)(g_vkst.pipes_built - g_prof_pipes0), g_prof_ns[0] * ms, g_prof_ns[1] * ms, (unsigned long long)(g_pkg_n - g_prof_npkg0),
          (g_pkg_ns - g_prof_pkg0) * ms, g_prof_ns[2] * ms, g_prof_ns[3] * ms, g_prof_ns[4] * ms, g_prof_ns[5] * ms, g_prof_ns[6] * ms, g_prof_ns[7] * ms, (tot > known ? tot - known : 0) * ms);
}
// Linear render targets (NVN LINEAR_RENDER_TARGET) are their storage on the Switch: the CPU can read what the GPU drew straight from the pool. Here a Vulkan image holds
// the drawing and the pool memory kept what it held before. Super Mario Odyssey's fluid surface (al::FluidSimulateWave: the Cap Kingdom ground fog's wave solver ends in a
// 128x128 RGBA16F linear target that the fog's vertex shader samples, and a 256x128 R32F one) is such a target. So a pass that drew into one copies each such colour
// target back to its storage, at its stride, marked as written by the GPU (the pools' copy-back carries it to the CPU). DM_VK_LIN_BACK=0 (live, A/B): not
static vkimg_t g_s0_image;   // slot 0's scratch target (DM_VK_SLOT0_FILL, below): where P_att[0].im is this, S.rt_col[0] is not the pass's target (the game's earlier one, or an alias's)
static void lin_back(unsigned written) {
    for (int i = 0; i < S.ncol && i < 8; i++) {
        if (!(written & (1u << i)) || P_ca[i].storeOp != VK_ATTACHMENT_STORE_OP_STORE) continue;
        vkimg_t *im = P_att[i].im; const tex_t *t = S.rt_has_col[i] ? &S.rt_col[i] : NULL; const vkfmt_t *f = t ? vk_fmt(t->d.format) : NULL;
        if (g_minimal_back && im && im!=&g_s0_image && t && t->mem && !g_rs_pass_scaled &&
            (t->d.flags & NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT) && P_att[i].range.levelCount==1)
            vk_minimal_store(im,t,P_att[i].range.baseMipLevel);
        if (!im || im == &g_s0_image || !t || !t->mem || !(t->d.flags & NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET) || !f || !f->bpb || f->bw > 1 || im->levels != 1 || im->layers != 1 || im->d != 1) continue;
        size_t stride, len; VkBuffer b; VkDeviceSize o;
        if (!vk_linear_span((uint64_t)im->w * f->bpb, t->d.stride,
                (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) ? t->L.align : 1,
                im->h, t->L.size, &stride, &len) || stride % f->bpb || stride / f->bpb > UINT32_MAX ||
                !vk_buf_at((uint64_t)(uintptr_t)t->mem, len, &b, &o) || o % f->bpb) continue;
        VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
        VkBufferImageCopy r = {o, (uint32_t)(stride / f->bpb), 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {im->w, im->h, 1}};
        vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r); vk_img_barrier_all(cb);
        void vk_gpu_wrote(uint64_t a, uint64_t n); vk_gpu_wrote((uint64_t)(uintptr_t)t->mem, len); vk_readback_unknown();
        { static int n; if (n++ < 4) VKLOG("linear render target %ux%u (nvn format %#x, stride %zu) copied back to its storage %p", im->w, im->h, t->d.format, stride, (void *)t->mem); }
    }
}
// A block-compressed image's stand-in (gfx_vk_tex.c vk_tex_view_as) and the image: the region of one level and its layers (a 3D image's depth slices), in blocks
// for the stand-in and in texels for the image, for the copies through a buffer in either direction. The buffer holds the blocks row by row as both read them
static int bc_region(const vkimg_t *d, uint32_t lv, uint32_t ly, uint32_t n, VkBufferImageCopy *rd, VkBufferImageCopy *rp, VkDeviceSize *bytes) {
    const vkimg_t *p = d->bc_of; const vkfmt_t *uf = vk_fmt(d->nvn_format);
    const vkfmt_t *cf = p ? vk_fmt(p->nvn_format) : NULL;
    // Validate the actual transfer independently of stand-in creation.
    if (!p || !uf || !cf || !cf->compressed || cf->dec || uf->compressed || uf->dec ||
        !cf->bw || !cf->bh || !cf->bpb || uf->bpb != cf->bpb ||
        lv >= 32 || lv >= p->levels || lv >= d->levels ||
        !p->w || !p->h || !d->w || !d->h) return 0;
    int is3d = p->vtype == VK_IMAGE_VIEW_TYPE_3D; if (!n) n = 1;
    uint32_t bw = d->w >> lv ? d->w >> lv : 1, bh = d->h >> lv ? d->h >> lv : 1, pw = p->w >> lv ? p->w >> lv : 1, ph = p->h >> lv ? p->h >> lv : 1;
    if (bw != 1 + (pw-1)/cf->bw || bh != 1 + (ph-1)/cf->bh ||
        is3d != (d->vtype == VK_IMAGE_VIEW_TYPE_3D)) return 0;
    uint32_t pl = p->layers, dl = d->layers;
    if (is3d) {
        if (!p->d || !d->d || ly > INT32_MAX) return 0;
        pl = p->d >> lv ? p->d >> lv : 1;
        dl = d->d >> lv ? d->d >> lv : 1;
    }
    if (ly >= pl || ly >= dl || n > pl-ly || n > dl-ly) return 0;
    VkDeviceSize count = (VkDeviceSize)bw * bh;
    if (count > UINT64_MAX / uf->bpb / n) return 0;
    *rd = (VkBufferImageCopy){0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, lv, is3d ? 0 : ly, is3d ? 1 : n}, {0, 0, is3d ? (int32_t)ly : 0}, {bw, bh, is3d ? n : 1}};
    *rp = *rd; rp->imageExtent.width = pw; rp->imageExtent.height = ph;
    *bytes = count * uf->bpb * n; return 1;
}
// Only the private scratch span connects the two transfers. The full
// image dependencies before and after each round trip remain in place.
static void bc_scratch_barrier(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize bytes) {
    VkBufferMemoryBarrier mb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, NULL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, b, off, bytes};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 1, &mb, 0, NULL);
}
// Before a pass that draws into a stand-in: the level and layers it draws, copied from the image (image → buffer → stand-in), so that what the pass does not cover
// keeps the image's blocks when bc_draw_back copies them back. A new image (never used: its blocks undefined) leaves the stand-in as it is
static void bc_fill(vkimg_t *d, uint32_t lv, uint32_t ly, uint32_t n) {
    vkimg_t *p = d->bc_of; VkBufferImageCopy rd, rp; VkDeviceSize bytes; VkBuffer sb; VkDeviceSize so;
    if (!p || p->layout == VK_IMAGE_LAYOUT_UNDEFINED || !bc_region(d, lv, ly, n, &rd, &rp, &bytes) || !vk_scratch(bytes, 16, &sb, &so)) return;
    rd.bufferOffset = rp.bufferOffset = so;
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    vkCmdCopyImageToBuffer(cb, p->img, VK_IMAGE_LAYOUT_GENERAL, sb, 1, &rp); bc_scratch_barrier(cb, sb, so, bytes);
    vkCmdCopyBufferToImage(cb, sb, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rd); vk_img_barrier_all(cb);
}
// After a pass that drew into a stand-in: the level and layers it drew, copied into the image as blocks through scratch memory (stand-in → buffer → image, the
// second copy as an upload's)
static void bc_draw_back(unsigned written) {
    for (int i = 0; i < 8; i++) { if (!(written & (1u << i))) continue; vkimg_t *d = P_att[i].im; if (!d || !d->bc_of) continue;
        vkimg_t *p = d->bc_of; VkBufferImageCopy rd, rp; VkDeviceSize bytes; VkBuffer sb; VkDeviceSize so;
        if (!bc_region(d, P_att[i].bc_lv, P_att[i].bc_ly, P_att[i].bc_nly, &rd, &rp, &bytes) || !vk_scratch(bytes, 16, &sb, &so)) continue;
        rd.bufferOffset = rp.bufferOffset = so;
        VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, p); vk_img_barrier_all(cb);
        vkCmdCopyImageToBuffer(cb, d->img, VK_IMAGE_LAYOUT_GENERAL, sb, 1, &rd); bc_scratch_barrier(cb, sb, so, bytes);
        vkCmdCopyBufferToImage(cb, sb, p->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rp); vk_img_barrier_all(cb);
        p->gpu_w = 1;
        if ((P_color_cleared | P_color_drawn) & (1u << i)) vk_tex_note_content_write(p, VK_CONTENT_GPU); }
}
int vk_rs_pass_idle(void) { return S.pass_open==0; }
static void plain_alias_store_clear(void) {
    // Shader memory writes can conflict with attachment stores.
    if (g_pass_wmem) return;
    VkRect2D area = P_ri.renderArea;
    if (P_ri.layerCount != 1 || area.offset.x || area.offset.y) return;
    unsigned certified = 0;
    for (unsigned i = 0; i < P_ri.colorAttachmentCount && i < 8; ++i) {
        vkimg_t *im = P_att[i].im;
        const VkImageSubresourceRange *r = &P_att[i].range;
        if (!im || !im->plain_alias_layout.bpb || !im->pool || im->off < 0 || im->size <= 0 ||
            !im->wseq || !im->content_seq || im->content_kind != VK_CONTENT_GPU ||
            !((P_color_cleared | P_color_drawn) & (1u << i)) || !P_ca[i].imageView ||
            !((P_ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && (P_color_cleared & (1u << i))) ||
              (P_ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && (P_plain_alias_loaded & (1u << i)))) ||
            P_ca[i].storeOp != VK_ATTACHMENT_STORE_OP_STORE ||
            P_ca[i].resolveImageView || im->rs_backing || im->bc_of ||
            im->levels != 1 || im->layers != 1 || im->d != 1 || im->samples != 1 ||
            r->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || r->baseMipLevel || r->levelCount != 1 ||
            r->baseArrayLayer || r->layerCount != 1 || area.extent.width != im->w || area.extent.height != im->h) continue;
        // Reject any simultaneous attachment backed by overlapping guest bytes.
        int conflict = 0;
        for (unsigned j = 0; j < 9; ++j) {
            if (j == i || (j < 8 && (j >= P_ri.colorAttachmentCount || !P_ca[j].imageView)) ||
                (j == 8 && !P_ri.pDepthAttachment && !P_ri.pStencilAttachment)) continue;
            const vkimg_t *o = P_att[j].im;
            if (!o || o->pool != im->pool) continue;
            if (o->off < 0 || o->size <= 0 ||
                (o->off >= im->off ? (uint64_t)(o->off - im->off) < (uint64_t)im->size :
                                      (uint64_t)(im->off - o->off) < (uint64_t)o->size)) { conflict = 1; break; }
        }
        if (conflict) continue;
        im->plain_alias_write = im->wseq;
        certified = 1;
    }
    if (certified) ++g_guest_clear_revision;
}
static void guest_store_clear(void) {
    plain_alias_store_clear();
    vkimg_t *im = P_att[0].im;
    VkRect2D area = P_ri.renderArea;
    const VkImageSubresourceRange *range = &P_att[0].range;
    // A potential attachment writer is not proof of initialized pixels.
    // Certify only the actual complete, stored color producer.
    if (g_pass_wmem || !(P_color_cleared & 1u) ||
        !im || !im->wseq || !im->content_seq || im->content_kind != VK_CONTENT_GPU ||
        im->fmt != VK_FORMAT_R8G8B8A8_UNORM || im->levels != 1 ||
        im->layers != 1 || im->d != 1 || im->samples != 1 || im->rs_backing || im->bc_of ||
        range->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || range->baseMipLevel ||
        range->levelCount != 1 || range->baseArrayLayer || range->layerCount != 1 ||
        P_ri.layerCount != 1 || P_ri.colorAttachmentCount != 1 || !P_ca[0].imageView ||
        P_ca[0].loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR ||
        P_ca[0].storeOp != VK_ATTACHMENT_STORE_OP_STORE || P_ca[0].resolveImageView ||
        area.offset.x || area.offset.y || area.extent.width != im->w || area.extent.height != im->h)
        return;
    im->guest_clear_frame = g_tex_frame + 1;
    im->guest_clear_write = im->wseq;
    im->guest_clear_content = im->content_seq;
    im->guest_clear_submit = mtl_last_fence() + 1;
    ++g_guest_clear_revision;
}

static unsigned bc_copyback_mask(unsigned written) {
    // An unchanged LOAD/STORE attachment already has its original blocks in
    // the parent. Keep the legacy copies if shader writes or discard semantics
    // prevent proving that the attachment contents were preserved.
    if (g_pass_wmem) return written;
    unsigned unchanged = written & ~(P_color_cleared | P_color_drawn);
    for (unsigned i = 0; i < 8; ++i)
        if ((unchanged & (1u << i)) && P_ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
            P_ca[i].storeOp == VK_ATTACHMENT_STORE_OP_STORE) written &= ~(1u << i);
    return written;
}

#include "gfx_vk_resolution_scene.inc"
static uint64_t P_feedback_fs;
static void guest_staged_timing_end(VkCommandBuffer cb);
void vk_end_pass(void) {
    if (g_x_listpasses && S.pass_open == 1) { Dl_info di; void *ra = __builtin_return_address(0); uintptr_t base = dladdr((void *)vk_end_pass, &di) ? (uintptr_t)di.dli_fbase : 0; VKLOG("    ended from %#llx (%llu draws)", (unsigned long long)((uintptr_t)ra - base), (unsigned long long)g_pass_draws); list_reads("it"); }   // (DM_VK_TRACE_PASS=-2: who ends each pass)
    if (S.pass_open == 1 && g_pass_draws >= 8 && P_ri.pDepthAttachment &&
        capture_level_timeline(atomic_load_explicit(&g_pd_user_pending, memory_order_relaxed)))
        g_pd_frame_has_scene = 1;
    if (S.pass_open == 2 && P_cleared) (void)pass_commit();   // only clears: the pass still runs, for its load ops
    unsigned written = 0;
    if (S.pass_open == 1) {
        written = g_pass_draws ? 0xffu : P_color_cleared;
        if (S.rp_pass) vkCmdEndRenderPass(vk_cmd()); else vkCmdEndRendering(vk_cmd());
        guest_staged_timing_end(vk_cmd());
        if (g_input_pending) input_capture_end_pass();
        for (int a = 0; a < 8; ++a) if ((P_color_cleared | P_color_drawn) & (1u << a)) vk_tex_note_content_write(P_att[a].im, VK_CONTENT_GPU);
        unsigned ds_writes=0;
        if (g_rs_replay && g_rs_frame.target!=100 && P_att[8].im)
            ds_writes=rs_scene_publish_ds(P_att[8].im,P_ds_drawn);
        if (rs_scene_active) rs_scene_end(vk_cmd(),P_color_cleared|P_color_drawn,ds_writes);
        bc_draw_back(bc_copyback_mask(written));
        for (int a = 0; a < 8; ++a) if ((P_color_cleared | P_color_drawn) & (1u << a)) vk_tex_bc_alias_publish(vk_cmd(), P_att[a].im);
        void vk_pass_ts(int end, uint32_t w, uint32_t h, uint32_t fmt, uint32_t draws); vk_pass_ts(1, S.pass_w, S.pass_h, (uint32_t)S.cfmt[0], (uint32_t)g_pass_draws | (g_pass_draws ? (uint32_t)((g_pass_bb[2] - g_pass_bb[0]) & 0xffff) << 16 : 0));  pass_dump(); if (g_x_tracepass >= 0 && g_sub_pass - 1 == g_x_tracepass) { setenv("DM_VK_TRACE_PASS", "-1", 1); g_x_tracepass = -1; } }
    if (S.pass_open == 1) guest_store_clear();
    if (S.pass_open == 1 && g_lin_back) lin_back(P_color_cleared | P_color_drawn);
    if (S.pass_open == 1) crumb_mark(0);
    if (g_rs_work.pending)
        nx_rs_work_end(&g_rs_work,S.pass_open==1?g_pass_draws:0,g_rs_pass_scaled);
    if (g_rs_pass_scaled && S.pass_open==1 && g_pass_draws && g_rs_recorded_passes<(UINT32_MAX>>NX_RS_PERCENT_BITS)) {
        g_rs_recorded_passes++;
        if (atomic_load_explicit(&g_pd_user_pending, memory_order_relaxed) &&
            (uint64_t)g_rs_raster.pw * g_rs_raster.ph >
                (uint64_t)g_capture_largest_scaled.pw * g_capture_largest_scaled.ph)
            g_capture_largest_scaled = g_rs_raster;
    }
    S.pass_open = 0; S.bound_pipe = VK_NULL_HANDLE; g_tf_in_pass = 0;
    P_feedback_fs=0;
    rs_scene_active=0;
    g_rs_pass_scaled = 0;
}
// a pass end before something that reads or writes pool memory other than through a uniform binding (copies, fills, dispatches, buffer ↔ texture
// copies, the submission's end): the deferred uniform updates land first (draws read them through their shadows, so ordinary pass ends keep them)
void vk_end_pass_land(void) { vk_end_pass(); if (vk_sub_open()) vk_ubd_land(vk_cmd()); }
// Invalidation may consume a clear through a different backing. Materialize
// such clears before that barrier, including compressed and linear aliases.
static int deferred_clear_needs_store(void) {
    if (!P_cleared) return 0;
    if (P_plain_alias_active || g_rs_pass_scaled) return 1;
    for (unsigned i=0;i<8;i++) if (P_color_cleared & (1u<<i)) {
        const vkimg_t *im=P_att[i].im;
        if (!im || im->bc_of || im->bc_draw || im->plain_alias_layout.bpb ||
            (im->flags & NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) return 1;
    }
    return 0;
}
static int pass_whole(VkRect2D r) { return !r.offset.x && !r.offset.y && r.extent.width >= P_ri.renderArea.extent.width && r.extent.height >= P_ri.renderArea.extent.height; }
// An empty colour slot 0 (DM_VK_SLOT0_FILL; opt-in, any GPU). A pass whose colour attachments start past slot 0 (slot 0 a null view, VK_ATTACHMENT_UNUSED in a render
// pass) hung the GPU of an Adreno 830 and lost the device every frame: a OnePlus Pad 3 (driver 0x8032004a) whose pass bound a target in slot 5 with slots 0-4 empty, which a
// later pass drew into as slot 0; a scratch target in slot 0 alone fixed it (droidplay-core 87bd41d62, the idea). Not reproduced with nx2android: no such hang is known on
// the Odin 3 (Adreno 830, Qualcomm's driver 512.800), so it is opt-in. Slot 0 of such a pass gets a scratch RGBA8 image at least the pass's size (one, grown when a pass
// is larger; the one before goes to vk_defer_free_*, destroyed once the GPU is past the submissions that name it), loaded and stored DONT_CARE, a transient attachment
// in lazily allocated memory where the device has such a type (on a tiler it never leaves tile memory), and the pipelines write nothing to it (prepare_draw: write
// mask 0 where P_att[0] is the scratch). Single-sample, single-layer passes only. DM_VK_SLOT0_FILL=1 (start-up): on; off by default
static VkImageView g_s0_view; static uint64_t g_s0_passes; static int g_s0_failed;
static int slot0_fill_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("DM_VK_SLOT0_FILL");
        on = e && *e && atoi(e) != 0;
        VKLOG("empty colour slot 0: %s (DM_VK_SLOT0_FILL%s; %s)", on ? "a scratch target there in multi-target passes" : "left empty", e && *e ? "" : " default off", V.props.deviceName); }
    return on;
}
// whether a pass of ncol colour slots, slot 0 without a view, gets the scratch there
static int slot0_fill_wanted(int ncol, int slot0_view, uint32_t samples, uint32_t layers) { return ncol > 1 && !slot0_view && samples == 1 && layers == 1 && slot0_fill_on(); }
static int slot0_scratch(uint32_t w, uint32_t h) {   // the scratch image, at least w x h; 0: none could be made (the slot stays empty)
    if (g_s0_view && g_s0_image.w >= w && g_s0_image.h >= h) return 1;
    if (g_s0_failed) return 0;
    vkimg_t im = {0}; VkImageView v = VK_NULL_HANDLE;
    im.w = w > g_s0_image.w ? w : g_s0_image.w; im.h = h > g_s0_image.h ? h : g_s0_image.h;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {im.w, im.h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
                            VK_IMAGE_LAYOUT_UNDEFINED};   // (transient: only ever an attachment, never loaded or stored)
    if (vkCreateImage(V.dev, &ci, NULL, &im.img)) goto fail;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(V.dev, im.img, &mr);
    uint32_t mt = vk_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, 0);   // lazily allocated where there is such a type
    if (mt == UINT32_MAX) mt = vk_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);                                 // else device-local, as any target
    if (mt == UINT32_MAX) goto fail;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt};
    VkResult r = vkAllocateMemory(V.dev, &ai, NULL, &im.mem);
    if (r || vkBindImageMemory(V.dev, im.img, im.mem, 0)) goto fail;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, im.img, VK_IMAGE_VIEW_TYPE_2D, ci.format, {0, 0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(V.dev, &vi, NULL, &v)) goto fail;
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                              VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im.img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(vk_cmd(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    im.fmt = ci.format; im.usage = ci.usage; im.aspect = VK_IMAGE_ASPECT_COLOR_BIT; im.d = im.layers = im.levels = im.samples = 1; im.vtype = VK_IMAGE_VIEW_TYPE_2D; im.layout = VK_IMAGE_LAYOUT_GENERAL;
    VKLOG("empty colour slot 0: scratch target %ux%u%s (DM_VK_SLOT0_FILL)", im.w, im.h, V.mem.memoryTypes[mt].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT ? ", lazily allocated" : "");
    if (g_s0_view) { vk_defer_free_view(g_s0_view); vk_defer_free_image(g_s0_image.img, g_s0_image.mem); }   // the smaller one: once the GPU is past the submissions that name it
    g_s0_image = im; g_s0_view = v; return 1;
fail:
    VKLOG("[RED] empty colour slot 0: no scratch target %ux%u could be made: such passes keep it empty from here", im.w, im.h); g_s0_failed = 1;
    if (v) vkDestroyImageView(V.dev, v, NULL);
    if (im.img) vkDestroyImage(V.dev, im.img, NULL);
    if (im.mem) vkFreeMemory(V.dev, im.mem, NULL);
    return 0;
}
// Actual replay geometry for pre-authorized scaled backing owners. Do not
// infer physical dimensions from a requested setting. Native-only passes
// retain their existing mixed-size semantics.
static int resolution_configure_pass(void) {
    nx_rs_draw_extent ext[9] = {0}, chosen;
    int scaled=0;
    for (unsigned i=0;i<9;i++) {
        vkimg_t *im=P_att[i].im; if (!im) continue;
        const vk_rs_variant *v=im->rs_backing;
        ext[i]=(nx_rs_draw_extent){P_att[i].w,P_att[i].h,v?v->physical_w:P_att[i].w,v?v->physical_h:P_att[i].h,1};
        if (v && (v->physical_w!=im->w || v->physical_h!=im->h)) {
            scaled=1;
            if (v->image!=im->img || P_att[i].w!=im->w || P_att[i].h!=im->h ||
                P_att[i].layers!=1 || P_att[i].fmt!=im->fmt) return 0;
        }
    }
    if (!scaled) return 1;
    if (!nx_rs_draw_group(ext,9,&chosen) || chosen.lw!=P_ri.renderArea.extent.width ||
        chosen.lh!=P_ri.renderArea.extent.height || P_ri.layerCount!=1 ||
        !nx_rs_raster_init(&g_rs_raster,chosen.lw,chosen.lh,chosen.pw,chosen.ph)) return 0;
    P_ri.renderArea.extent=(VkExtent2D){chosen.pw,chosen.ph};
    for (unsigned i=0;i<9;i++) if (ext[i].live) { P_att[i].w=ext[i].pw; P_att[i].h=ext[i].ph; }
    g_rs_pass_scaled=1;
    return 1;
}
// Attachment preflight runs before resolving views, including clear-only passes.
static int resolution_preflight_targets(int *scaled) {
    nx_rs_draw_extent ext[9]={0},chosen;
    *scaled=0;
    for (int i=0;i<9;i++) {
        if (i<8 && (i>=S.rt_n || !S.rt_has_col[i])) continue;
        if (i==8 && !S.rt_has_dep) continue;
        const tex_t *t=i==8?&S.rt_dep:&S.rt_col[i];
        const view_t *v=i==8?(S.rt_has_dview?&S.rt_dview:NULL):(S.rt_has_cview[i]?&S.rt_cview[i]:NULL);
        int r=vk_rs_preflight_view(t,v,1,&ext[i]);
        if (r==2) return 0;
        *scaled |= r==1;
    }
    return !*scaled || (nx_rs_draw_group(ext,9,&chosen) &&
        !slot0_fill_on() && !g_pd_state && !g_x_listpasses);
}
static void resolution_restore_before_recording(void) {
    vk_end_pass();
    if (!vk_rs_cache_restore_all()) die("[vk] resolution: preflight native restoration failed");
}
static int begin_pass(void) {
    if (S.pass_open) return 1;
    g_rs_pass_scaled = 0;
    if (g_rs_replay && vk_rs_cache_has_scaled()) {
        int scaled;
        if (!resolution_preflight_targets(&scaled)) resolution_restore_before_recording();
    }
    int psplit = g_psplit_now; g_psplit_now = 0;   // a pass split (prepare_draw): taken before any early return, so the flag never forces a later pass's cut
    VkCommandBuffer cb = vk_cmd();
    VkRenderingAttachmentInfo *ca = P_ca; memset(ca, 0, sizeof P_ca);
    for (int i = 0; i < 9; i++) {
        P_att[i].im = NULL;
        P_att[i].range = (VkImageSubresourceRange){0};
    }
    VkRenderingAttachmentInfo da = {0}, sa = {0};
    uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = UINT32_MAX, samples = 1; int ncol = 0, have = 0;
    for (int i = 0; i < S.rt_n; i++) {
        S.cfmt[i] = VK_FORMAT_UNDEFINED;
        ca[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO; ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL; ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (!S.rt_has_col[i]) continue;
        vkimg_t *im; VkImageView v = vk_tex_view(&S.rt_col[i], S.rt_has_cview[i] ? &S.rt_cview[i] : NULL, 0xff, 0, 1, &im);
        if (!v) continue;
        vk_tex_prepare(cb, im);
        uint32_t lv = vk_view_range.baseMipLevel;
        uint32_t iw = vk_view_mip_extent(im->w, lv), ih = vk_view_mip_extent(im->h, lv);
        // a block-compressed texture drawn into through an uncompressed view (RGBA32UI over BC3: one texel per 4x4 block, Mario Kart 8 Deluxe compressing its
        // reflection cubemaps on the GPU) is that view's size in blocks: with the texel size the render area was 16 times the attachment, which Vulkan does not allow (the render area must lie within every attachment view)
        { const vkfmt_t *tf = vk_fmt(S.rt_col[i].d.format), *vf = S.rt_has_cview[i] && S.rt_cview[i].set_format ? vk_fmt(S.rt_cview[i].format) : tf;
          if (tf && vf && tf->compressed && !tf->dec && !vf->compressed && tf->bw && tf->bh) { if (!im->bc_of) { iw = (iw + tf->bw - 1) / tf->bw; ih = (ih + tf->bh - 1) / tf->bh; }   // (a stand-in is in blocks already: vk_tex_view_as)
              static int said; if (!said++) VKLOG("colour target: block-compressed format %#x drawn through view format %#x: pass in blocks, %ux%u", S.rt_col[i].d.format, S.rt_cview[i].format, iw, ih); } }
        if (iw < w) w = iw; if (ih < h) h = ih; samples = im->samples; have = 1;
        ca[i].imageView = v; S.cfmt[i] = vk_view_fmt; ncol = i + 1; P_att[i].im = im;   // (the view's format: a render pass's attachment and its pipelines take it)
        P_att[i].fmt = vk_view_fmt; P_att[i].layers = vk_view_layers ? vk_view_layers : 1; P_att[i].w = iw; P_att[i].h = ih;
        P_att[i].range = vk_view_range;
        P_att[i].bc_lv = im->bc_lv; P_att[i].bc_ly = im->bc_ly; P_att[i].bc_nly = im->bc_nly;
        if (im->bc_of) bc_fill(im, im->bc_lv, im->bc_ly, im->bc_nly);   // (before the pass begins: what it does not cover keeps the image's blocks)
        if (P_att[i].layers < layers) layers = P_att[i].layers;
    }
    for (int i=0;i<8;i++) P_alias_views[i]=ca[i].imageView;
    P_alias_slots=color_alias_slots((uint32_t)ncol,P_alias_views);
    color_alias_map((uint32_t)ncol,P_alias_views,S.chmask.mask,P_alias);
    for (int i=0;i<ncol;i++) if (P_alias[i]!=i) {
        ca[i].imageView=VK_NULL_HANDLE;ca[i].loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;ca[i].storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        S.cfmt[i]=VK_FORMAT_UNDEFINED;P_att[i].im=NULL;
        static int said;if (!said++) VKLOG("inactive colour attachment alias: slot %d uses slot %u (one image load/store)",i,(unsigned)P_alias[i]);
    }
    note_color_attachment_overlap(ncol);
    S.dfmt = VK_FORMAT_UNDEFINED; S.daspect = 0;
    if (S.rt_has_dep) {
        vkimg_t *im; VkImageView v = vk_tex_view(&S.rt_dep, S.rt_has_dview ? &S.rt_dview : NULL, 0xff, 0, 1, &im);
        if (v) {
            vk_tex_prepare(cb, im);
            uint32_t lv = vk_view_range.baseMipLevel;
            uint32_t iw = vk_view_mip_extent(im->w, lv), ih = vk_view_mip_extent(im->h, lv);
            if (iw < w) w = iw; if (ih < h) h = ih; samples = im->samples; have = 1;
            da = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v, VK_IMAGE_LAYOUT_GENERAL, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE};
            S.dfmt = im->fmt; S.daspect = im->aspect; P_att[8].im = im; P_att[8].fmt = vk_view_fmt; P_att[8].layers = vk_view_layers ? vk_view_layers : 1; P_att[8].w = iw; P_att[8].h = ih;
            P_att[8].range = vk_view_range;
            if (P_att[8].layers < layers) layers = P_att[8].layers;
            if (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) sa = da;
        }
    }
    if (!have) {
        // No target set at all (a target that failed to bind still skips): an attachment-less pass. FFT's UI composite draws into its window image with image
        // stores in passes with no colour or depth target; skipped, the screen stayed black. Its size is the viewport's (else the scissor's), clamped to the device
        int none = !S.rt_has_dep; for (int i = 0; i < S.rt_n && i < 8; i++) if (S.rt_has_col[i] || S.rt_bad[i]) none = 0;
        static int notarget = -1; if (notarget < 0) { const char *e = getenv("DM_VK_X_NOTARGET"); notarget = !(e && !atoi(e)); }   // DM_VK_X_NOTARGET=0: skip these too, as before (A/B)
        if (!none || !notarget) { VKRED_ONCE(30, "draw with no usable render target: skipped"); return 0; }
        float ex = fmaxf(S.vp[0][0], 0.f) + fabsf(S.vp[0][2]), ey = fmaxf(S.vp[0][1], 0.f) + fabsf(S.vp[0][3]);
        if (S.vp[0][2] == 0.f && S.vp[0][3] == 0.f && S.sc_set) { ex = (float)S.sc.x + (float)S.sc.w; ey = (float)S.sc.y + (float)S.sc.h; }   // (set_dynamic's fallback)
        uint32_t mw = V.props.limits.maxFramebufferWidth, mh = V.props.limits.maxFramebufferHeight;
        w = ex >= 1.f ? (uint32_t)ceilf(ex) : 1; h = ey >= 1.f ? (uint32_t)ceilf(ey) : 1;
        if (mw && w > mw) w = mw; if (mh && h > mh) h = mh;
        layers = 1; samples = 1; ncol = 0; have = 1;
        for (int i = 0; i < 8; i++) S.cfmt[i] = VK_FORMAT_UNDEFINED;
        S.dfmt = VK_FORMAT_UNDEFINED; S.daspect = 0;
        static int said; if (!said++) VKLOG("draw with no render target: attachment-less pass %ux%u", w, h);
    }
    if (have && slot0_fill_wanted(ncol, ca[0].imageView != VK_NULL_HANDLE, samples, layers) && slot0_scratch(w, h)) {   // an empty slot 0 gets the scratch (DM_VK_SLOT0_FILL, opt-in; above)
        ca[0] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, g_s0_view, VK_IMAGE_LAYOUT_GENERAL, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
                                            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE};
        S.cfmt[0] = VK_FORMAT_R8G8B8A8_UNORM; P_att[0].im = &g_s0_image; P_att[0].fmt = VK_FORMAT_R8G8B8A8_UNORM; P_att[0].layers = 1; P_att[0].w = g_s0_image.w; P_att[0].h = g_s0_image.h;
        P_att[0].range = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (g_s0_passes++ < 4) VKLOG("empty colour slot 0: scratch target for a %ux%u pass with %d colour slots (DM_VK_SLOT0_FILL; %llu so far)", w, h, ncol, (unsigned long long)g_s0_passes);
    }
    // The cut (DM_VK_CB_DRAWS): only before a pass whose depth attachment no earlier pass of this submission drew with. Adreno keeps a low-resolution copy of a depth
    // attachment (LRZ) that it trusts within a command buffer; a pass that goes on with a depth buffer begun in an earlier command buffer had whole 8x8 blocks of its
    // nearest objects rejected in some frames (NEO: bushes, trees and the phone booth near the camera flickered light blue). DM_VK_X_CUTANY=1 cuts before any pass.
    // The rule looks only at the pass at the cut: a later pass may still go on with a depth buffer drawn before it. Hades II cuts before its depth-less passes and then
    // goes on with the 1280x720 D24S8 of the passes before the cut: its lights went out for single frames while Melinoe walked near them (one-frame dark spikes in
    // 6-23 of 600 recorded frames; 0 with DM_VK_CB_DRAWS=0, also 2-15 with the parts submitted together, 135 without the LRZ touches). Such a pass first gets a texel of its
    // depth written back (lrz_touch), the transfer write that made Adreno drop a stale LRZ for Xenoblade Chronicles 3 (DM_VK_LRZ_TOUCH=0 leaves it out)
    // The write has its own cost: Animal Crossing: New Horizons' island lost its lit ground in a full-width band over the top third (the first bin row of a later pass)
    // in 6-22 of 60 frames with it, 0 of 60 with only a read at the cut (DM_VK_LRZ_TOUCH bit 16 without bit 8) or with no cuts; the texel at the far corner instead
    // of the first kept the band at the top. That profile runs uncut (DM_VK_CB_DRAWS=0, also 2.4 ms less GPU); the default here stays the write Hades II was checked with
    static uint64_t g_cuts; int cut_touch = 0;
    vkimg_t *dim = da.imageView ? P_att[8].im : NULL;
    // Keep a reused D16 shadow array in one ordinary replay part on RADV.
    // CUTANY was tuned on Adreno and bypasses the depth continuity guard.
    const int radv_shadow_array = V.driver_id == VK_DRIVER_ID_MESA_RADV && dim &&
        dim->fmt == VK_FORMAT_D16_UNORM && dim->layers > 1 && (dim->usage & VK_IMAGE_USAGE_SAMPLED_BIT);
    int cut_limit=vk_replay_draw_limit(g_x_cbdraws,g_x_taildraws,g_ord_parts,g_psplit);
    if (psplit || (cut_limit > 0 && g_cb_draws >= cut_limit && (!dim || dim->depth_sub != g_set_epoch || (g_x_cutany && !radv_shadow_array)))) {   // (a pass split: prepare_draw checked the depth rule and the part budget)
        void vk_cmd_split(void); if (g_x_landcut) vk_ubd_land(vk_cmd());
        if (psplit) vk_cmd_split(); else if (g_ord_parts < 15) { vk_cmd_split(); g_ord_parts++; }   // ordinary cuts as before MAIN_CBS 32 (refused past 15; g_cuts still counts, as it did)
        g_cb_draws = 0; cb = vk_cmd(); g_cuts++;   // no pass is open here; deferred uniform updates stay deferred (draws read their shadows)
    }
    if (dim) { cut_touch = (g_lrz_touch & (LRZ_CUT | LRZ_CUT_RD)) && dim->depth_sub == g_set_epoch && dim->depth_cut != g_cuts; dim->depth_sub = g_set_epoch; dim->depth_cut = g_cuts; }
    { static int n; uint32_t cs[9] = {0}; int any = 0, mis = 0; uint32_t s0 = 0;   // multisampled passes: every attachment's sample count (they must agree)
      for (int i = 0; i < ncol; i++) if (ca[i].imageView && P_att[i].im != &g_s0_image) { const vkimg_t *im2 = P_att[i].im; cs[i] = im2 ? im2->samples : 0; if (cs[i] > 1) any = 1; if (!s0) s0 = cs[i]; else if (cs[i] != s0) mis = 1; }
      if (da.imageView) { const vkimg_t *im2 = P_att[8].im; cs[8] = im2 ? im2->samples : 0; if (cs[8] > 1) any = 1; if (s0 && cs[8] != s0) mis = 1; }
      if ((any || mis) && n < 10) { n++; VKLOG("pass %ux%u samples: colour %u %u %u %u, depth %u%s", w, h, cs[0], cs[1], cs[2], cs[3], cs[8], mis ? " MISMATCH" : ""); } }
    if (!g_x_nobar) vk_img_barrier_all(cb);
    if (cut_touch) lrz_touch(dim, (g_lrz_touch & LRZ_CUT) != 0);   // (after the barrier: the earlier command buffer's depth writes come first)
    if (g_x_depth) { da.loadOp = sa.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; da.storeOp = sa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; }
    if (g_x_color) for (int i = 0; i < ncol; i++) ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    P_da = da; P_sa = sa; P_cleared = 0; P_color_cleared = 0; P_color_drawn = 0; P_ds_drawn = 0; P_plain_alias_loaded = P_plain_alias_active = 0;
    // Both plain and compressed-block consumers may need the recorded
    // attachment writes before a descriptor memo can be reused.
    for (int i=0;i<ncol;++i) {
        const vkimg_t *im=P_att[i].im;
        if (!im || !ca[i].imageView) continue;
        if (im->plain_alias_layout.bpb) P_plain_alias_active |= 1u<<i;
        else if (im->novl) {
            const vkfmt_t *f=vk_fmt(im->nvn_format);
            if (f && f->is_int && !f->compressed && !f->dec) P_plain_alias_active |= 1u<<i;
        }
    }
    P_ri = (VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {w, h}}, layers, 0, (uint32_t)ncol, P_ca,
                             (S.daspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? &P_da : NULL, (S.daspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? &P_sa : NULL};
    if (g_rs_replay && vk_rs_cache_has_scaled() && !resolution_configure_pass()) { VKLOG("[resolution] incompatible physical attachment group; replay refused"); return 0; }
    S.pass_open = 2; S.pass_w = w; S.pass_h = h; S.samples = samples; S.ncol = ncol; S.bound_pipe = VK_NULL_HANDLE;
    return 1;
}
// A STORE can race shader sampling even when the draw disables depth
// writes. The captured fog and effects passes sample their bound depth.
// Vulkan 1.3 STORE_OP_NONE keeps a LOAD-only pass free of attachment stores.
static int stencil_read_only(void) {
    if (!(S.daspect & VK_IMAGE_ASPECT_STENCIL_BIT) || !S.ds.st) return 1;
    if ((S.swmask[0] & 0xff) && (S.ds.fail_f > NVN_STENCIL_OP_KEEP ||
        S.ds.zfail_f > NVN_STENCIL_OP_KEEP || S.ds.zpass_f > NVN_STENCIL_OP_KEEP)) return 0;
    if ((S.swmask[1] & 0xff) && (S.ds.fail_b > NVN_STENCIL_OP_KEEP ||
        S.ds.zfail_b > NVN_STENCIL_OP_KEEP || S.ds.zpass_b > NVN_STENCIL_OP_KEEP)) return 0;
    return 1;
}
static int depth_stencil_read_only(void) {
    if (V.props.apiVersion < VK_API_VERSION_1_3 || !S.daspect || g_x_depth ||
        !(P_att[8].im->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    if ((S.daspect & VK_IMAGE_ASPECT_DEPTH_BIT) && S.ds.dt && S.ds.dw) return 0;
    return stencil_read_only();
}

// Avoid a color attachment STORE racing its sampled read when the
// captured composition shader does not write that slot. This is not an
// implementation of writable feedback loops.
static int shader_wmem(vkshader_t *s);
extern int g_bis_on, g_bis_trace;
static unsigned color_read_only_slots(void) {
    if (V.props.apiVersion<VK_API_VERSION_1_3 || V.driver_id!=VK_DRIVER_ID_MESA_RADV ||
        !S.sh[1] || g_x_nflat || g_bis_on ||
        g_bis_trace>=0 || g_spv_alt || g_x_color || S.rast_discard || g_rs_pass_scaled) return 0;
    unsigned slots=vk_color_read_slots(S.sh[1]->key,S.sh[1]->out_locs,S.chmask.mask);
    if (!slots || shader_wmem(S.sh[0]) || shader_wmem(S.sh[1]) || shader_wmem(S.sh[2])) return 0;
    for (unsigned i=0;i<8;i++) if (slots&(1u<<i)) {
        vkimg_t *im=P_att[i].im;
        if (i>=(unsigned)S.ncol || !im || !P_ca[i].imageView || P_alias[i]!=i ||
            im->bc_of || im->bc_draw || im->rs_backing || im->plain_alias_layout.bpb ||
            !(im->usage&VK_IMAGE_USAGE_SAMPLED_BIT) || im->samples!=1 ||
            P_ca[i].resolveImageView || (P_alias_slots&(1u<<(4*i)))) slots&=~(1u<<i);
    }
    return slots;
}
static unsigned color_store_none_slots(void) {
    unsigned slots=0;
    for (unsigned i=0;i<8;i++) if (P_ca[i].imageView &&
        P_ca[i].storeOp==VK_ATTACHMENT_STORE_OP_NONE) slots|=1u<<i;
    return slots;
}
static void color_store_read_only(unsigned slots) {
    for (unsigned i=0;i<8;i++) {
        if (!P_ca[i].imageView) continue;
        if (P_ca[i].loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD || (P_color_cleared&(1u<<i))) slots&=~(1u<<i);
        if (slots&(1u<<i)) P_ca[i].storeOp=VK_ATTACHMENT_STORE_OP_NONE;
        else if (P_ca[i].storeOp==VK_ATTACHMENT_STORE_OP_NONE) P_ca[i].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    }
    static unsigned logged;
    if (slots && logged++<12) VKLOG("[composition-feedback] read-only color stores omitted %#x shader %016llx",
        slots,(unsigned long long)S.sh[1]->key);
}
static int color_read_clear_pending(unsigned slots) {
    return !!(slots&P_color_cleared);
}

static int rs_scene_draw(int defer) {
    return g_rs_scopes && g_rs_frame.target!=100 && S.rt_n>0 && !defer &&
        !S.rast_discard && !g_tf_on && !g_pd_state && !g_x_nobar && !g_x_color && !g_x_depth &&
        !g_bis_on && !g_x_listpasses && S.sh[0] && !vertex_debug_mode(S.sh[0]->key) &&
        !shader_wmem(S.sh[0]) && !shader_wmem(S.sh[1]) && !shader_wmem(S.sh[2]);
}
static VkImageAspectFlags rs_scene_tests(void) {
    return ((S.ds.dt || S.bounds.enable) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
        (S.ds.st ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}
static void rs_scene_start(unsigned color_ro) {
    if (S.pass_open!=2 || g_rs_pass_scaled || vk_rs_cache_has_scaled() ||
        P_plain_alias_active || color_ro || P_att[0].im==&g_s0_image) return;
    // Estimate pass cost by the opening shaders, target layout and load
    // pattern. No title IDs, addresses or known scene dimensions required.
    uint64_t key=(S.sh[1]?S.sh[1]->key:0) ^ (S.sh[0]->key*31u) ^
        ((uint64_t)S.pass_w<<32) ^ S.pass_h;
    unsigned loads=0;
    for (unsigned i=0;i<9;i++) if (P_att[i].im) {
        int load=(i==8?P_da.loadOp:P_ca[i].loadOp)==VK_ATTACHMENT_LOAD_OP_LOAD;
        loads+=load;
        key=key*UINT64_C(1099511628211) ^ ((uint64_t)P_att[i].fmt<<5) ^ (i<<1) ^ load;
    }
    VkImageAspectFlags required=rs_scene_tests();
    if ((nx_rs_work_admit(&g_rs_work,key,g_rs_frame.target,loads,!P_att[8].im) ||
         rs_scene_continues(P_att[8].im,required)) && rs_scene_begin(vk_cmd(),required)) {
        static unsigned logged;
        if (logged++<8) VKLOG("[resolution-scene] %ux%u -> %ux%u with native writeback",
            g_rs_raster.lw,g_rs_raster.lh,g_rs_raster.pw,g_rs_raster.ph);
    }
}
// A scissored or masked clear can commit a native pass before its first
// guest draw. Finish that clear once, then import its results into the
// regular scene path. Never split a pass with draws, a pending admission,
// transform feedback or a shared scaled backing.
static int rs_scene_after_clear(void) {
    return S.pass_open==1 && !g_pass_draws && !g_rs_pass_scaled &&
        !rs_scene_active && !g_rs_work.pending && !g_tf_in_pass &&
        !P_plain_alias_active && S.pass_w>=180 && S.pass_h>=180 &&
        (uint64_t)S.pass_w*S.pass_h>=320u*180u && !vk_rs_cache_has_scaled();
}
static uint64_t terrain_feedback_draw(void) {
    return S.sh[1] && !S.rast_discard ? terrain_feedback_key(S.sh[1]->key) : 0;
}
static void terrain_feedback_start(uint64_t fs) {
    if (!fs || S.pass_open!=2) return;
    P_feedback_fs=fs;
    // Scaled rendering already leaves all sampled inputs untouched.
    if (rs_scene_active || g_rs_pass_scaled || P_plain_alias_active) return;
    if (terrain_feedback_begin(vk_cmd())) {
        static unsigned logged;
        if (logged++<4) VKLOG("[terrain] isolated blend inputs %016llx %ux%u",
            (unsigned long long)fs,S.pass_w,S.pass_h);
    }
}
static int prepare_draw_pass(int defer) {
    int scene=rs_scene_draw(defer);
    uint64_t feedback=terrain_feedback_draw();
    // Publish the preceding producer before the first blend draw, including
    // folded clears. The next blend shader must see this one's output.
    if ((S.pass_open==1 && P_feedback_fs!=feedback) ||
        (S.pass_open==2 && feedback && P_cleared) ||
        (scene && rs_scene_after_clear()) ||
        (rs_scene_active && g_rs_pass_scaled && (!scene || (rs_scene_omitted & rs_scene_tests())))) vk_end_pass();
    if (!begin_pass()) return 0;
    int read_only = depth_stencil_read_only();
    unsigned color_ro=color_read_only_slots();
    if ((S.pass_open==1 && color_store_none_slots()!=color_ro) ||
        (S.pass_open==2 && color_read_clear_pending(color_ro)) ||
        (S.pass_open == 1 && read_only != (P_da.storeOp == VK_ATTACHMENT_STORE_OP_NONE ||
                                           P_sa.storeOp == VK_ATTACHMENT_STORE_OP_NONE)) ||
        (S.pass_open == 2 && read_only && (P_da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ||
                                          P_sa.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR))) {
        // In the pending case this commits the clear, so a read-only
        // draw still sees that clear via the next pass's LOAD.
        vk_end_pass();
        if (!begin_pass()) return 0;
        color_ro=color_read_only_slots();
        read_only=depth_stencil_read_only();
    }
    if (S.pass_open == 2) {
        color_store_read_only(color_ro);
        if (read_only) {
            if (P_da.imageView) P_da.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
            if (P_sa.imageView) P_sa.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
        } else {
            // A deferred draw may have been skipped before pass_commit.
            // Its uncommitted read-only policy must not discard later writes.
            if (P_da.storeOp == VK_ATTACHMENT_STORE_OP_NONE) P_da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            if (P_sa.storeOp == VK_ATTACHMENT_STORE_OP_NONE) P_sa.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        }
    }
    if (scene) rs_scene_start(color_ro);
    terrain_feedback_start(feedback);
    return defer || pass_commit();
}

static int begin_draw_pass(void) { return prepare_draw_pass(0); }

static VkRect2D scissor_rect(void) {
    int32_t x = 0, y = 0; int64_t x1 = S.pass_w, y1 = S.pass_h;
    if (S.sc_set) {
        int64_t sx = S.sc.x, sy = S.sc.y, sx1 = (int64_t)S.sc.x + S.sc.w, sy1 = (int64_t)S.sc.y + S.sc.h;
        if (g_lower_left && !g_flipy) { int64_t t = (int64_t)S.pass_h - sy1; sy1 = (int64_t)S.pass_h - sy; sy = t; }
        if (sx > x) x = (int32_t)sx; if (sy > y) y = (int32_t)sy; if (sx1 < x1) x1 = sx1; if (sy1 < y1) y1 = sy1;
    }
    if (x1 < x) x1 = x; if (y1 < y) y1 = y;
    if (g_rs_pass_scaled) {
        nx_rs_raster_rect r;
        if (!nx_rs_clip_scissor(&g_rs_raster,x,y,(uint32_t)(x1-x),(uint32_t)(y1-y),0,&r)) return (VkRect2D){{0,0},{0,0}};
        return (VkRect2D){{(int32_t)r.x,(int32_t)r.y},{r.w,r.h}};
    }
    return (VkRect2D){{x, y}, {(uint32_t)(x1 - x), (uint32_t)(y1 - y)}};
}
// A clear of some channels only (NVN's ClearColor mask): vkCmdClearAttachments writes every channel, so it is a draw of dm/android/shaders/maskclear.* with the mask as
// the colour write mask, cut to the clear's rectangle by the scissor. Paper Mario: The Thousand-Year Door clears alpha alone (mask 0x8) over a rectangle of its scene
// target when Mario comes out of the water: cleared in full, the floor and water there went black for a frame. One pipeline per pass layout, mask and attachment slot.
#include "maskclear_vert.spv.h"
#include "maskclear_layer_vert.spv.h"
#include "maskclear_layer_gs_vert.spv.h"
#include "maskclear_layer_geom.spv.h"
#include "maskclear_frag.spv.h"
#include "maskclear_uint_frag.spv.h"
#include "maskclear_sint_frag.spv.h"
#include "gfx_vk_maskclear_location.h"
#include "flatdbg_frag.spv.h"
#include "guest_spatial_frag.spv.h"
#include "guest_temporal_frag.spv.h"
#include "guest_staged_frag.spv.h"
static int fragment_attachment_class(VkFormat fmt);
typedef struct { uint32_t ncol, cfmt[8], dfmt, samples, mask, slot, layer_mode; } mckey;
static struct { VkPipelineLayout pl; VkShaderModule vs[3], gs, fs[3][8]; uint8_t layer_bad[3], fs_bad[3][8]; int bad; mckey k[32]; VkPipeline p[32]; int n; } g_mc;
// Oldest entry at index 0, newest at n-1. Cache access is replay-owner only.
static int mc_cache_lookup(const mckey *k, VkPipeline *out) {
    for (int i = 0; i < g_mc.n; i++) if (!memcmp(&g_mc.k[i], k, sizeof *k)) {
        *out = g_mc.p[i];
        int nmove = g_mc.n - i - 1;
        if (nmove) {
            memmove(&g_mc.k[i], &g_mc.k[i+1], (size_t)nmove * sizeof *k);
            memmove(&g_mc.p[i], &g_mc.p[i+1], (size_t)nmove * sizeof *out);
            g_mc.k[g_mc.n-1] = *k; g_mc.p[g_mc.n-1] = *out;
        }
        return 1; // Includes cached pipeline creation failures.
    }
    return 0;
}
static VkPipeline mc_cache_publish(const mckey *k, VkPipeline p) {
    if (g_mc.n == (int)(sizeof g_mc.k / sizeof *g_mc.k)) {
        // A recorded draw can still name this pipeline. The shared retire
        // worker destroys it after the reserved submission fence completes.
        if (g_mc.p[0]) vk_defer_free_pipeline(g_mc.p[0]);
        --g_mc.n;
        memmove(g_mc.k, g_mc.k+1, (size_t)g_mc.n * sizeof *k);
        memmove(g_mc.p, g_mc.p+1, (size_t)g_mc.n * sizeof p);
    }
    g_mc.k[g_mc.n] = *k; g_mc.p[g_mc.n++] = p;
    return p;
}
static VkPipeline mc_pipeline_for(unsigned slot, uint32_t mask, unsigned layer_mode,
        uint32_t standalone_fmt,uint32_t standalone_samples) {
    // Slot 8 is the stencil-only variant; no color or depth output.
    // Standalone texture clears always use dynamic rendering and have
    // a separate cache key even if the guest pass layout happens to match.
    int stencil = slot == 8;
    if (layer_mode > 2 || (standalone_fmt ? slot!=0 :
        (stencil ? !fmt_has_stencil(S.dfmt) :
        (slot >= 8 || slot >= (unsigned)S.ncol || !S.cfmt[slot])))) return VK_NULL_HANDLE;
    int cls = stencil ? 0 : fragment_attachment_class(standalone_fmt?standalone_fmt:S.cfmt[slot]);
    mckey k; memset(&k, 0, sizeof k);
    if (standalone_fmt) { k.ncol=1;k.cfmt[0]=standalone_fmt;k.samples=standalone_samples?standalone_samples:1; }
    else { k.ncol=(uint32_t)S.ncol;for (int i=0;i<S.ncol && i<8;i++) k.cfmt[i]=(uint32_t)S.cfmt[i];
        k.dfmt=(uint32_t)S.dfmt;k.samples=S.samples?S.samples:1; }
    k.mask=stencil?0:mask&15u;k.slot=slot;k.layer_mode=layer_mode|(standalone_fmt?4u:0u);
    VkPipeline cached; if (mc_cache_lookup(&k, &cached)) return cached;
    if (g_mc.bad || g_mc.layer_bad[layer_mode] || (!stencil && g_mc.fs_bad[cls][slot])) return VK_NULL_HANDLE;
    if (!g_mc.pl) {
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pr};
        if (vkCreatePipelineLayout(V.dev, &li, NULL, &g_mc.pl)) { g_mc.bad = 1; return VK_NULL_HANDLE; }
    }
    if (!g_mc.vs[layer_mode]) {
        const uint32_t *src = layer_mode == 1 ? maskclear_layer_vert_spv : layer_mode == 2 ? maskclear_layer_gs_vert_spv : maskclear_vert_spv;
        size_t bytes = layer_mode == 1 ? sizeof maskclear_layer_vert_spv : layer_mode == 2 ? sizeof maskclear_layer_gs_vert_spv : sizeof maskclear_vert_spv;
        VkShaderModuleCreateInfo vi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, src};
        if (vkCreateShaderModule(V.dev, &vi, NULL, &g_mc.vs[layer_mode])) { g_mc.layer_bad[layer_mode] = 1; return VK_NULL_HANDLE; }
    }
    if (layer_mode == 2 && !g_mc.gs) {
        VkShaderModuleCreateInfo gi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof maskclear_layer_geom_spv, maskclear_layer_geom_spv};
        if (vkCreateShaderModule(V.dev, &gi, NULL, &g_mc.gs)) { g_mc.layer_bad[2] = 1; return VK_NULL_HANDLE; }
    }
    if (!stencil && !g_mc.fs[cls][slot]) {
        const uint32_t *src = cls == 1 ? maskclear_uint_frag_spv : cls == 2 ? maskclear_sint_frag_spv : maskclear_frag_spv;
        size_t bytes = cls == 1 ? sizeof maskclear_uint_frag_spv : cls == 2 ? sizeof maskclear_sint_frag_spv : sizeof maskclear_frag_spv;
        uint32_t code[bytes / sizeof(uint32_t)];
        memcpy(code, src, bytes);
        VkShaderModuleCreateInfo fi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, code};
        if (!vk_maskclear_relocate(code, sizeof code / sizeof *code, slot) ||
            vkCreateShaderModule(V.dev, &fi, NULL, &g_mc.fs[cls][slot])) {
            g_mc.fs_bad[cls][slot] = 1;
            VKRED_ONCE(32, "masked clear fragment output unavailable for slot %u class %d", slot, cls);
            return VK_NULL_HANDLE;
        }
    }
    VkPipelineShaderStageCreateInfo ss[3] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, g_mc.vs[layer_mode], "main", NULL},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, stencil ? VK_NULL_HANDLE : g_mc.fs[cls][slot], "main", NULL},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_GEOMETRY_BIT, g_mc.gs, "main", NULL}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
    VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, (VkSampleCountFlagBits)k.samples, 0, 0, NULL, 0, 0};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    if (stencil) {
        ds.stencilTestEnable = VK_TRUE;
        ds.front = ds.back = (VkStencilOpState){VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE,
            VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xffu, 0xffu, 0};
    }
    VkPipelineColorBlendAttachmentState cba[8]; memset(cba, 0, sizeof cba);
    if (!stencil) cba[slot].colorWriteMask = k.mask;   // NVN's mask bits R G B A are Vulkan's
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, k.ncol, cba, {0, 0, 0, 0}};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, stencil ? 4u : 2u, dyn};
    VkFormat cf[8]; for (uint32_t i = 0; i < k.ncol; i++) cf[i] = (VkFormat)k.cfmt[i];
    VkFormat df = (VkFormat)k.dfmt; int has_stencil = fmt_has_stencil(df);
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, k.ncol, cf, df == VK_FORMAT_S8_UINT ? VK_FORMAT_UNDEFINED : df, has_stencil ? df : VK_FORMAT_UNDEFINED};
    VkRenderPass prp = !standalone_fmt && rp_on() ? rp_compat(k.ncol, k.cfmt, k.dfmt, k.samples) : VK_NULL_HANDLE;
    unsigned stages = layer_mode == 2 ? 3u : 2u;
    if (stencil) { ss[1] = ss[2]; --stages; } // fixed-function stencil, no fragment shader
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, prp ? NULL : &rci, 0, stages, ss, &vin, &ia, NULL, &vs, &rs, &ms, &ds, &cb, &dy, g_mc.pl, prp, 0, VK_NULL_HANDLE, -1};
    VkPipeline p = VK_NULL_HANDLE;
    if ((!prp && !V.has_dynrender) || vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &p)) { VKRED_ONCE(32, "masked clear pipeline failed: partial clear unavailable"); p = VK_NULL_HANDLE; }
    vk_pipeline_cache_changed();
    return mc_cache_publish(&k, p);
}
static VkPipeline mc_pipeline(unsigned slot,uint32_t mask,unsigned layer_mode) {
    return mc_pipeline_for(slot,mask,layer_mode,0,0);
}
static int g_bc_stale;
static int clear_masked(const p_clear_color *c, VkRect2D r) {   // 1 = done
    if (c->index < 0 || c->index >= S.ncol || c->index >= 8 || !S.cfmt[c->index]) return 0;
    uint32_t layers = P_ri.layerCount ? P_ri.layerCount : 1;
    VkPipeline p = VK_NULL_HANDLE;
    if (layers == 1) p = mc_pipeline((unsigned)c->index,c->mask,0);
    else {
        if (V.has_vertex_layer) p = mc_pipeline((unsigned)c->index,c->mask,1);
        if (!p && V.has_gs) p = mc_pipeline((unsigned)c->index,c->mask,2);
    }
    if (!p) return 0;
    if (!pass_commit()) return 0;
    VkCommandBuffer cb = vk_cmd();
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); S.bound_pipe = VK_NULL_HANDLE;
    VkViewport vp = {0, 0, (float)P_ri.renderArea.extent.width, (float)P_ri.renderArea.extent.height, 0, 1}; vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &r);
    int cls = fragment_attachment_class(S.cfmt[c->index]);
    union { float f[4]; uint32_t u[4]; int32_t i[4]; } rgba;
    for (int i = 0; i < 4; i++) {
        if (cls == 1) rgba.u[i] = nvn_clear_u32(c->rgba[i]);
        else if (cls == 2) rgba.i[i] = nvn_clear_i32(c->rgba[i]);
        else rgba.f[i] = (float)c->rgba[i];
    }
    vkCmdPushConstants(cb, g_mc.pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof rgba, &rgba);
    vkCmdDraw(cb, 3, layers, 0, 0);
    g_bc_stale = 1;   // the next draw sets its viewport, scissor and bindings again (bc_fresh)
    return 1;
}
static void clear_color(const p_clear_color *c) {
    if (!(c->mask & 0xf) || !begin_pass()) return;
    if (c->index < 0 || c->index >= S.ncol) return;
    p_clear_color mapped=*c;mapped.index=P_alias[c->index];c=&mapped;
    if (P_ca[c->index].storeOp == VK_ATTACHMENT_STORE_OP_NONE) {
        // A clear is a write even when the preceding draw was read-only.
        if (S.pass_open==1) {
            vk_end_pass();
            if (!begin_pass()) return;
        }
        P_ca[c->index].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    }
    if (S.cfmt[c->index] == VK_FORMAT_UNDEFINED || P_att[c->index].im == &g_s0_image || !(c->mask & 0xf)) return;   // (slot 0's scratch is the game's empty slot: nothing to clear)
    if ((c->mask & 0xf) != 0xf) { VkRect2D r = scissor_rect(); if (!r.extent.width || !r.extent.height) return;
        if (clear_masked(c, r)) { P_color_cleared |= 1u << c->index; return; }
        VKRED_ONCE(31, "unsupported partial channel clear mask %#x slot %d format %d: skipped to preserve other channels", c->mask, c->index, S.cfmt[c->index]); return; }
    VkClearAttachment a = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)c->index, {{{c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3]}}}};
    int cls = fragment_attachment_class(S.cfmt[c->index]);
    if (cls) for (int i = 0; i < 4; i++) { if (cls == 2) a.clearValue.color.int32[i] = nvn_clear_i32(c->rgba[i]); else a.clearValue.color.uint32[i] = nvn_clear_u32(c->rgba[i]); }
    // every layer of the pass: NVN clears the whole bound target, and a layered pass (a 3D texture drawn slice by slice, the layer from a geometry shader) cleared
    // only its layer 0 here. FINAL FANTASY RESONANCE adds its lights into 32x32x32 volumes (vertex shader f701ff79cec258e6, 32 instances, additive blend): slices 1-31
    // kept what earlier frames added, and the pass of fog boxes that reads them (vertex shader 1300ca45ddca3566) came out different every frame on its first road
    // (pass dumps over 4 frames, centre of the road: 29.6, 40.7, 31.7, 39.7; with every layer cleared 30.4 in each, the passes before it the same either way)
    VkClearRect r = {scissor_rect(), 0, P_ri.layerCount ? P_ri.layerCount : 1};
    if (!r.rect.extent.width || !r.rect.extent.height) return;
    if (S.pass_open == 2 && (c->mask & 0xf) == 0xf && pass_whole(r.rect)) {   // the whole attachment before any draw: its load op
        P_ca[c->index].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; P_ca[c->index].clearValue.color = a.clearValue.color; P_cleared = 1; P_color_cleared |= 1u << c->index; g_vkst.folded++; return;
    }
    if (!pass_commit()) return;
    if (r.rect.extent.width && r.rect.extent.height) {
        vkCmdClearAttachments(vk_cmd(), 1, &a, 1, &r);
        P_color_cleared |= 1u << c->index;
    }
}
static int clear_stencil_masked(uint32_t ref, uint32_t mask, VkRect2D r) {
    uint32_t layers = P_ri.layerCount ? P_ri.layerCount : 1;
    VkPipeline p = VK_NULL_HANDLE;
    if (layers == 1) p = mc_pipeline(8,0,0);
    else {
        if (V.has_vertex_layer) p = mc_pipeline(8,0,1);
        if (!p && V.has_gs) p = mc_pipeline(8,0,2);
    }
    if (!p || !pass_commit()) return 0;
    VkCommandBuffer cb = vk_cmd();
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    S.bound_pipe = VK_NULL_HANDLE;
    VkViewport vp = {0, 0, (float)P_ri.renderArea.extent.width, (float)P_ri.renderArea.extent.height, 0, 1};
    vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &r);
    vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, mask);
    vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, ref);
    vkCmdDraw(cb, 3, layers, 0, 0);
    g_bc_stale = 1;
    return 1;
}
static void clear_ds(const p_clear_ds *c) {
    uint32_t mask = (uint32_t)c->stencil_mask & 0xffu;
    if (!c->depth_mask && !mask) return;
    if (!begin_pass() || !S.daspect) return;
    VkImageAspectFlags as = (c->depth_mask ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (mask ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    as &= S.daspect; if (!as) return;
    VkClearRect r = {scissor_rect(), 0, P_ri.layerCount ? P_ri.layerCount : 1};   // every layer (clear_color)
    // A native empty scissor cannot write; preserve a read-only open pass.
    // Scaled extents can change when reopened, so keep the old split there.
    if (!g_rs_pass_scaled && (!r.rect.extent.width || !r.rect.extent.height)) return;
    if (S.pass_open == 1 && ((rs_scene_active && (as & rs_scene_omitted)) ||
                              P_da.storeOp == VK_ATTACHMENT_STORE_OP_NONE ||
                              P_sa.storeOp == VK_ATTACHMENT_STORE_OP_NONE)) {
        vk_end_pass();
        if (!begin_pass()) return;
        r = (VkClearRect){scissor_rect(), 0, P_ri.layerCount ? P_ri.layerCount : 1};
    }
    if (!r.rect.extent.width || !r.rect.extent.height) return;
    // A pending read-only draw may never have been recorded. The clear
    // can make this pass writable in place, without another pass setup.
    if (S.pass_open == 2) {
        if (P_da.storeOp == VK_ATTACHMENT_STORE_OP_NONE) P_da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (P_sa.storeOp == VK_ATTACHMENT_STORE_OP_NONE) P_sa.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    if (g_x_tracepass == -2) VKLOG("--- depth-stencil clear: depth %g (mask %d), stencil %d (mask %#x), %ux%u at %d,%d, in pass %d%s", c->depth, (int)c->depth_mask, (int)c->stencil, (unsigned)c->stencil_mask,
        r.rect.extent.width, r.rect.extent.height, r.rect.offset.x, r.rect.offset.y, g_sub_pass - 1 + (S.pass_open == 2), S.pass_open == 2 ? " (before its first draw)" : "");
    // vkCmdClearAttachments replaces the entire stencil value. Only full
    // masks can use it (or a load-op clear); partial masks need a draw.
    int partial = (as & VK_IMAGE_ASPECT_STENCIL_BIT) && mask != 0xffu;
    if (partial) as &= ~VK_IMAGE_ASPECT_STENCIL_BIT;
    if (as) {
        VkClearAttachment a = {as, 0, {.depthStencil = {c->depth, (uint32_t)c->stencil & 0xffu}}};
        if (S.pass_open == 2 && pass_whole(r.rect)) {
            if (as & VK_IMAGE_ASPECT_DEPTH_BIT) { P_da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; P_da.clearValue.depthStencil = a.clearValue.depthStencil; }
            if (as & VK_IMAGE_ASPECT_STENCIL_BIT) { P_sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; P_sa.clearValue.depthStencil = a.clearValue.depthStencil; }
            P_cleared = 1; g_vkst.folded++;
        } else {
            if (!pass_commit()) return;
            vkCmdClearAttachments(vk_cmd(), 1, &a, 1, &r);
            P_ds_drawn |= as;
        }
    }
    if (partial) {
        if (clear_stencil_masked((uint32_t)c->stencil & 0xffu, mask, r.rect))
            P_ds_drawn |= VK_IMAGE_ASPECT_STENCIL_BIT;
        else VKRED_ONCE(193, "partial stencil clear unavailable: skipped to preserve unmasked bits");
    }
}

// ---------------- formats and enums ----------------
static VkFormat vertex_format(int f, int want_int, int want_sint) {
    static const uint16_t rgb[] = {VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16_UNORM,
        VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32_SINT};
    static const uint16_t rgb_scaled[] = {VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32_SINT};
    VkFormat v;
    if (f >= 0x19 && f <= 0x24) v = (VkFormat)rgb[f - 0x19];
    else if (f >= 0x5D && f <= 0x62) v = (VkFormat)rgb_scaled[f - 0x5D];
    else { const vkfmt_t *e = vk_fmt(f); v = e ? e->vk : VK_FORMAT_UNDEFINED; }
    static uint8_t checked[0x100];   // a format the device cannot read as a vertex attribute gives undefined values: named once
    if (v != VK_FORMAT_UNDEFINED && f > 0 && f < 0x100 && !checked[f]) { checked[f] = 1; VkFormatProperties fp = format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, v);
        if (!(fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) VKLOG("[RED] vertex attribute format %#x (vk %d): the device cannot read it as a vertex attribute", f, v); }
    if (want_int) {   // the shader declared an integer input: the attribute must be an integer format of the same layout
        switch (v) {
        case VK_FORMAT_R32_SFLOAT: return want_sint ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_UINT;
        case VK_FORMAT_R32G32_SFLOAT: return want_sint ? VK_FORMAT_R32G32_SINT : VK_FORMAT_R32G32_UINT;
        case VK_FORMAT_R32G32B32_SFLOAT: return want_sint ? VK_FORMAT_R32G32B32_SINT : VK_FORMAT_R32G32B32_UINT;
        case VK_FORMAT_R32G32B32A32_SFLOAT: return want_sint ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT;
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_USCALED: return want_sint ? VK_FORMAT_R8G8B8A8_SINT : VK_FORMAT_R8G8B8A8_UINT;
        case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_USCALED: return want_sint ? VK_FORMAT_R16G16_SINT : VK_FORMAT_R16G16_UINT;
        case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_USCALED: return want_sint ? VK_FORMAT_R16G16B16A16_SINT : VK_FORMAT_R16G16B16A16_UINT;
        default: return v;
        }
    }
    return v;
}
static const VkBlendFactor BF[0x65] = {
    [1] = VK_BLEND_FACTOR_ZERO, [2] = VK_BLEND_FACTOR_ONE, [3] = VK_BLEND_FACTOR_SRC_COLOR, [4] = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, [5] = VK_BLEND_FACTOR_SRC_ALPHA,
    [6] = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, [7] = VK_BLEND_FACTOR_DST_ALPHA, [8] = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, [9] = VK_BLEND_FACTOR_DST_COLOR,
    [10] = VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, [11] = VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, [0x10] = VK_BLEND_FACTOR_SRC1_COLOR, [0x11] = VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
    [0x12] = VK_BLEND_FACTOR_SRC1_ALPHA, [0x13] = VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA, [0x61] = VK_BLEND_FACTOR_CONSTANT_COLOR, [0x62] = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
    [0x63] = VK_BLEND_FACTOR_CONSTANT_ALPHA, [0x64] = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA};
static VkBlendFactor bfac(unsigned f) { return f < 0x65 && (f == 1 || BF[f]) ? BF[f] : VK_BLEND_FACTOR_ONE; }
static VkBlendOp bop(unsigned e) { return e >= 1 && e <= 5 ? (VkBlendOp)(e - 1) : VK_BLEND_OP_ADD; }
static VkCompareOp cmpop(unsigned f) { return f >= 1 && f <= 8 ? (VkCompareOp)(f - 1) : VK_COMPARE_OP_ALWAYS; }
static VkStencilOp sop(unsigned o) { return o >= 1 && o <= 8 ? (VkStencilOp)(o - 1) : VK_STENCIL_OP_KEEP; }
static VkPrimitiveTopology topo(int p) {
    switch (p) { case 0: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST; case 1: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST; case 2: case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
                 case 5: case 8: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; case 6: case 9: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
                 case 0xA: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY; case 0xB: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
                 case 0xC: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY; case 0xD: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY; case 0xE: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
                 default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; }
}

// ---------------- programs and pipelines ----------------
static uint64_t key64(const uint8_t k[8]) { uint64_t v = 0; for (int i = 0; i < 8; i++) v = v << 8 | k[i]; return v; }
// DM_NVN_SHDUMP (debugging; hle_nvn.c then keeps each program's control sections): a shader missing from the bundle is written to <files>/shader_<key>.bin as its 0x880-byte
// control section followed by its code area (control +0x704 bytes), so it can be looked for in the game files (Xenoblade Chronicles 3's title had one such program)
static void shader_dump(const prog_t *p, unsigned i, uint64_t kk) {
    static int on = -1; if (on < 0) on = getenv("DM_NVN_SHDUMP") != NULL;
    if (!on || i >= p->nstage || !p->sd[i].control || !p->sd[i].data) return;
    uint32_t ncode; memcpy(&ncode, (const uint8_t *)p->sd[i].control + 0x704, 4);
    const char *dir = getenv("DM_ROOT"); char path[1024]; snprintf(path, sizeof path, "%s/shader_%016llx.bin", dir ? dir : ".", (unsigned long long)kk);
    FILE *f = fopen(path, "wb"); if (!f) return;
    fwrite(p->sd[i].control, 1, 0x880, f); if (ncode < (1u << 24)) fwrite((const void *)(uintptr_t)p->sd[i].data, 1, ncode, f); fclose(f);
    VKLOG("shader %016llx written to %s", (unsigned long long)kk, path);
}
static void bind_program(const p_bind_program *bp) {
    // NVN binds by stage mask (vertex 1, fragment 2, geometry 4, tessellation 8 / 0x10, compute 0x20): only the masked stages change, so a game that keeps
    // its vertex and fragment shaders in programs of their own (NEO, AI: THE SOMNIUM FILES) binds them one after the other and draws with both.
    // prog_key's index is the position in the program's shader array (as the game passed them to SetShaders), not the stage: the stage is the bundle's.
    int vk_shader_stage(uint64_t key);
    uint32_t mask = bp->stages ? (uint32_t)bp->stages & 0x3f : 0x3f;
    for (int st = 0; st < 6; st++) if (mask >> st & 1) S.sh[st] = NULL;
    S.prog = bp->prog;
    if (S.prog) for (unsigned i = 0; i < 6; i++) {
        uint8_t k[8]; if (!prog_key(S.prog, i, k)) break;
        uint64_t kk = key64(k); int st = kk ? vk_shader_stage(kk) : -1;
        if (kk && st < 0) {   // the draw or dispatch is skipped. Logged once per shader (the first 16 binds were 4 shaders of Xenoblade Chronicles 3 over and over, which hid others)
            static uint64_t seen[256]; static int nseen; int known = 0; for (int j = 0; j < nseen; j++) if (seen[j] == kk) { known = 1; break; }
            if (!known && nseen < 256) { seen[nseen++] = kk; void vk_shader_missing(uint64_t key); vk_shader_missing(kk); shader_dump(S.prog, i, kk); } }
        if (st < 0 || st > 5 || !(mask >> st & 1)) continue;
        S.sh[st] = vk_shader(kk, st);
    }
    S.prog_ok = S.sh[0] || S.sh[5];   // a vertex-only program draws depth only (prepare_draw)
}
typedef struct {
    uint64_t key[3]; uint32_t topo, restart, raster_discard, cull, front, mode, depth_clamp, bias_en, debug_mode;
    // depth_clamp bit 0 is clipping behavior, bit 1 enables NVN depth bounds.
    uint32_t dt, dw, df, st, sf[2], sfail[2], szfail[2], szpass[2];
    uint32_t nattr; struct { uint32_t loc, binding, fmt, off; } attr[16];
    uint32_t nbind; struct { uint32_t binding, stride, rate, divisor; } bind[17];
    uint32_t ncol, cfmt[8], dfmt, samples, a2c, blend_en, logic_en, logic_op, wmask[8];
    struct { uint32_t src, dst, srca, dsta, eq, eqa; } bl[8];
    uint32_t clip_neg1, alt, fdz, dual;   // fdz: the fragment shader's variant that writes gl_FragDepth = gl_FragCoord.z (fdz below); dual: its dual-source variant (below)
    uint32_t guest_filter;
    uint64_t um[3], im[3], r32[3];   // each stage's sampled bindings given integer views (vk_shader_module)
} pkey;
#include "gfx_vk_pkey_normalize.h"
#include "gfx_vk_pkey_memo.h"
static nvn_hmap g_pipes = {.klen = sizeof(pkey)}; static pthread_mutex_t g_pipe_mu = PTHREAD_MUTEX_INITIALIZER;   // the replay thread and the prewarm threads
static VkPipeline build_pipeline(const pkey *k, VkPipelineLayout layout, vkshader_t *const stg[3]);
static void pipe_record(const pkey *k);
// The last key and its pipeline (the replay thread's only; pipelines are never dropped): runs of draws with one pipeline skip the 992-byte hash and the lock
static pkey g_last_failed_key;
static const pkey *g_last_k;
static VkPipeline g_last_p;
// Graphics map entries are immutable once published; only replay owns this memo.
static vk_pkey_memo g_graphics_memo;
static void graphics_remember(const pkey *k, VkPipeline p) {
    if (p && p != (VkPipeline)VK_PIPE_FAILED && p != (VkPipeline)VK_PIPE_PENDING && p != (VkPipeline)VK_PIPE_BUILDING) {
        // Only this function changes memo entries, and it replaces the last
        // pointer immediately. Memo hits need no second copy of the large key.
        g_last_k = &vk_pkey_memo_put(&g_graphics_memo, k, p)->key;
    } else {
        g_last_failed_key = *k;
        g_last_k = &g_last_failed_key;
    }
    g_last_p = p;
}
// Pipelines built in the background. A pipeline met for the first time costs the driver's compile on the replay thread, 20-35 ms each on Adreno 830 (no pipeline
// libraries there): in Super Mario Odyssey the first cap throw at a breakable object, the first swim, made 2-7 new pipelines a frame (175 ms frames, seen as 40, 30
// fps or lower for a moment), then never again in that run; the prewarm (below) covers what an earlier run met. A draw whose pipeline does not exist yet is queued for
// a background thread and left out until it is built, a few frames, when every target of its pass was drawn in each of the two presents before: a target drawn every
// frame shows it a few frames late. Not two presents at any time: an image kept from the title screen and drawn once at a scene's load lost SMO's fog for the run. A target drawn for the first time (an environment map made once) builds at once, as a draw left out there would stay missing, and so
// do rasterizer-discard and transform-feedback draws (they write memory later draws read). Age goes by the image: counted by size and format instead, SMO's first scene
// after Resume lost its coin counter and tutorial movie for good and showed the Cap Kingdom fog unparted (targets drawn once, in classes the title screen had aged).
// So a capture's new full-screen targets still build at once (SMO's first frog capture: 33 pipelines, two 300 ms frames, once). So do passes into a linear render target:
// the CPU reads it (lin_back), and SMO's fog wave solver feeds what it reads into the next step, so one step left out lost the Cap Kingdom fog for the run.
// DM_VK_ASYNC_PIPE=0 (live): every pipeline is built at once
#define PIPE_PENDING ((VkPipeline)VK_PIPE_PENDING)
static pthread_cond_t g_pipe_ready = PTHREAD_COND_INITIALIZER;
enum { APQ = 256 };
static pkey g_apq[APQ]; static int g_apq_h, g_apq_t, g_apq_on;   // queued keys (a draw left out counts as skipped for no pipeline)
static pthread_mutex_t g_apq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_apq_cv = PTHREAD_COND_INITIALIZER;
static void *async_pipe_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk async pipe");
    for (;;) {
        pthread_mutex_lock(&g_apq_mu); while (g_apq_h == g_apq_t) pthread_cond_wait(&g_apq_cv, &g_apq_mu);
        pkey k = g_apq[g_apq_t % APQ]; g_apq_t++; pthread_mutex_unlock(&g_apq_mu);
        vkshader_t *stg[3] = {0}; VkPipeline p = (VkPipeline)1;
        for (int s = 0; s < 3; s++) if (k.key[s] && !(s == 1 && k.raster_discard)) stg[s] = vk_shader(k.key[s], s);
        if (stg[0]) { VkDescriptorSetLayout dsl[5] = {0}; int nsets = 0;
            for (int s = 0; s < 3; s++) if (stg[s]) { dsl[stg[s]->set] = stg[s]->dsl; if (stg[s]->set + 1 > nsets) nsets = stg[s]->set + 1; }
            uint64_t t0 = tick(); p = build_pipeline(&k, vk_pipeline_layout(dsl, nsets), stg);
            { static int n; if (n++ < 6) VKLOG("pipeline built in the background in %.1f ms (shaders %016llx %016llx)", (tick() - t0) / 1e6, (unsigned long long)k.key[0], (unsigned long long)k.key[1]); } }
        pthread_mutex_lock(&g_pipe_mu);
        if (vk_pipe_finish_locked(&g_pipes,&k,&g_pipe_ready,VK_PIPE_PENDING,p,0)) {
            if (p && p != (void *)1) pipe_record(&k);
        } else if (p && p != (void *)1) vkDestroyPipeline(V.dev,p,NULL);
        pthread_mutex_unlock(&g_pipe_mu);
    }
    return NULL;
}
static int shader_wmem(vkshader_t *s);
static int async_pipe_allowed(const pkey *k) {
    if (!g_async_pipe || k->guest_filter || k->raster_discard || (S.sh[0] && S.sh[0]->xfb) || (S.sh[2] && S.sh[2]->xfb)) return 0;
    // Repeated attachment use does not make storage side effects skippable.
    for (int stage = 0; stage < 3; ++stage)
        if (shader_wmem(S.sh[stage])) return 0;
    for (int i = 0; i < S.ncol && i < 8; i++) if (S.rt_has_col[i] && (S.rt_col[i].d.flags & NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) return 0;   // (the CPU reads it: lin_back)
    for (int i = 0; i < S.ncol && i < 8; i++) if (S.rt_has_col[i]) {
        const vkfmt_t *f = vk_fmt(S.rt_has_cview[i] && S.rt_cview[i].set_format ? S.rt_cview[i].format : S.rt_col[i].d.format);
        if (f && f->is_int) return 0; // persistent integer tables/compressed blocks cannot skip writes
    }
    if (g_minimal_back)
        for (int i=0;i<S.ncol && i<8;i++)
            if (S.rt_has_col[i] && (S.rt_col[i].d.flags & NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT)) return 0;
    int natt = 0; for (int i = 0; i < 9; i++) { const vkimg_t *a = P_att[i].im; if (!a) continue; natt++; if (a->rt_frames < 3) {
            if (g_prof_on) { static int n; if (n++ < 300) VKLOG("pipeline built here: attachment %d %ux%u nvn format %#x drawn in %llu presents in a row (shaders %016llx %016llx)", i, a->w, a->h, a->nvn_format, (unsigned long long)a->rt_frames, (unsigned long long)k->key[0], (unsigned long long)k->key[1]); }
            return 0; } }   // (counted in this present too)
    return natt != 0;
}
static int async_pipe(const pkey *k) {
    if (!async_pipe_allowed(k)) return 0;
    pthread_mutex_lock(&g_pipe_mu);
    pthread_mutex_lock(&g_apq_mu);
    if (!g_apq_on) {
        for (int i=0;i<2;i++) {
            pthread_t t; pthread_attr_t a; pthread_attr_init(&a);
            pthread_attr_setdetachstate(&a,PTHREAD_CREATE_DETACHED);
            if (!pthread_create(&t,&a,async_pipe_thread,NULL)) ++g_apq_on;
            pthread_attr_destroy(&a);
        }
    }
    int ok = g_apq_on && g_apq_h-g_apq_t<APQ &&
        vk_pipe_reserve_locked(&g_pipes,k,VK_PIPE_PENDING);
    if(ok){g_apq[g_apq_h%APQ]=*k;g_apq_h++;pthread_cond_signal(&g_apq_cv);}
    pthread_mutex_unlock(&g_apq_mu);
    pthread_mutex_unlock(&g_pipe_mu);
    return ok;
}
// A key queued by a skippable draw can become required on a later pass.
// Move it ahead of speculative work if a worker has not taken it yet.
// Called with g_pipe_mu held, in the same lock order as async_pipe().
static void async_pipe_prioritize(const pkey *k) {
    pthread_mutex_lock(&g_apq_mu);
    for (int i = g_apq_t; i < g_apq_h; ++i) {
        pkey *queued = &g_apq[i % APQ];
        if (memcmp(queued, k, sizeof *k)) continue;
        if (i != g_apq_t) {
            pkey *first = &g_apq[g_apq_t % APQ];
            *queued = *first;
            *first = *k;
        }
        break;
    }
    pthread_mutex_unlock(&g_apq_mu);
}
static VkPipeline graphics_lookup_locked(const pkey *k) {
    // A queued background compile may skip only a draw that still satisfies
    // the asynchronous eligibility contract. Persistent targets must wait.
    VkPipeline p=nvn_hm_get(&g_pipes,k);
    if(p==(VkPipeline)VK_PIPE_BUILDING || p==PIPE_PENDING) {
        int allow_pending=async_pipe_allowed(k);
        int waiting=p==(VkPipeline)VK_PIPE_BUILDING||!allow_pending;
        if (p == PIPE_PENDING && waiting) async_pipe_prioritize(k);
        if(waiting)vk_prewarm_demand_begin(&g_prewarm_admission);
        p=vk_pipe_wait_locked(&g_pipes,k,&g_pipe_mu,&g_pipe_ready,allow_pending);
        if(waiting)vk_prewarm_demand_end(&g_prewarm_admission,tnow());
    }
    return p;
}
uint64_t g_graphics_demand_builds, g_graphics_demand_ns;
static _Atomic uint64_t g_demand_builds, g_demand_build_ns;

static void record_demand_pipeline(uint64_t elapsed) {
    atomic_fetch_add_explicit(&g_demand_builds, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_demand_build_ns, elapsed, memory_order_relaxed);
}

void mtl_create_stats(uint64_t *libs, uint64_t *pipelines) {
    *libs = 0;
    *pipelines = atomic_load_explicit(&g_demand_builds, memory_order_relaxed);
}

void mtl_create_ns(uint64_t *libs, uint64_t *pipelines) {
    *libs = 0;
    *pipelines = atomic_load_explicit(&g_demand_build_ns, memory_order_relaxed);
}
static VkPipeline build_pipeline_mode(const pkey *,VkPipelineLayout,vkshader_t *const [3],int);

// Bound the time spent trying cache hits before sending optional draws to
// workers. A cache miss must release its claim without recording a failure.
typedef struct { uint64_t frame, ns; unsigned attempts; } cache_probes;
static int cache_probe_allow(cache_probes *b,uint64_t frame) {
    if (b->frame!=frame) *b=(cache_probes){.frame=frame};
    if (b->attempts>=4 || b->ns>=1000000) return 0;
    b->attempts++;
    return 1;
}
static VkPipeline try_cached_graphics(const pkey *k,VkPipelineLayout layout) {
    static cache_probes budget;
    if (!cache_probe_allow(&budget,g_tex_frame)) return VK_NULL_HANDLE;
    uint64_t start=tick();
    pthread_mutex_lock(&g_pipe_mu);
    int owner=vk_pipe_reserve_locked(&g_pipes,k,VK_PIPE_BUILDING);
    pthread_mutex_unlock(&g_pipe_mu);
    if (!owner) return VK_NULL_HANDLE;
    vkshader_t *stg[3]={S.sh[0],S.sh[1],S.sh[2]};
    VkPipeline p=build_pipeline_mode(k,layout,stg,1);
    pthread_mutex_lock(&g_pipe_mu);
    int published=vk_pipe_finish_locked(&g_pipes,k,&g_pipe_ready,VK_PIPE_BUILDING,p,1);
    if (p && p!=(VkPipeline)1) {
        if (published) { pipe_record(k); graphics_remember(k,p); }
        else { vkDestroyPipeline(V.dev,p,NULL); p=VK_NULL_HANDLE; }
    }
    pthread_mutex_unlock(&g_pipe_mu);
    budget.ns+=tick()-start;
    return p==(VkPipeline)1?VK_NULL_HANDLE:p;
}
static VkPipeline graphics_pipeline(const pkey *k, VkPipelineLayout layout) {
    if (g_last_p && !memcmp(k, g_last_k, sizeof *k)) return g_last_p == (void *)1 ? VK_NULL_HANDLE : g_last_p;
    const vk_pkey_memo_entry *cached = vk_pkey_memo_find(&g_graphics_memo, k);
    if (cached) { g_last_k = &cached->key; g_last_p = cached->pipeline; return g_last_p; }
    pthread_mutex_lock(&g_pipe_mu); VkPipeline p=graphics_lookup_locked(k); pthread_mutex_unlock(&g_pipe_mu);
    if (p == PIPE_PENDING) return VK_NULL_HANDLE;
    if (p) { graphics_remember(k, p); return p == (void *)1 ? VK_NULL_HANDLE : p; }
    if (g_cache_probe && async_pipe_allowed(k)) {
        p=try_cached_graphics(k,layout);
        if (p) return p;
    }
    if (async_pipe(k)) return VK_NULL_HANDLE;
    // Recheck after the queue attempt: a prewarm worker may have reserved
    // this key since the first lookup.
    pthread_mutex_lock(&g_pipe_mu);
    p=graphics_lookup_locked(k);
    if (!p) vk_pipe_reserve_locked(&g_pipes,k,VK_PIPE_BUILDING);
    pthread_mutex_unlock(&g_pipe_mu);
    if (p == PIPE_PENDING) return VK_NULL_HANDLE;
    if (p) { graphics_remember(k, p); return p==(void *)1?VK_NULL_HANDLE:p; }
    vkshader_t *stg[3] = {S.sh[0], S.sh[1], S.sh[2]};
    vk_prewarm_demand_begin(&g_prewarm_admission);
    uint64_t start = tick();
    p = build_pipeline(k, layout, stg);
    uint64_t elapsed = tick() - start;
    vk_prewarm_demand_end(&g_prewarm_admission,tnow());
    g_graphics_demand_builds++;
    g_graphics_demand_ns += elapsed;
    record_demand_pipeline(elapsed);
    if (g_prof_on) g_prof_ns[0] += elapsed;
    if (elapsed >= 8000000) {
        static unsigned reported;
        if (reported++ < 32)
            VKLOG("graphics first use: present %llu VS %016llx FS %016llx GS %016llx %.2f ms",
                  (unsigned long long)g_tex_frame, (unsigned long long)k->key[0],
                  (unsigned long long)k->key[1], (unsigned long long)k->key[2], elapsed / 1e6);
    }
    pthread_mutex_lock(&g_pipe_mu);
    if (vk_pipe_finish_locked(&g_pipes,k,&g_pipe_ready,VK_PIPE_BUILDING,p,0)) {
        if (p && p != (void *)1) { pipe_record(k); graphics_remember(k, p); }
    }
    pthread_mutex_unlock(&g_pipe_mu);
    return p == (void *)1 ? VK_NULL_HANDLE : p;
}
// ---- pipeline prewarm: observed pipelines are recorded in the private Vulkan cache and made again at the next boot on background
// threads, before the game reaches it, so a scene seen once never stalls a frame on a pipeline compile again (the driver's compile, not the
// pipeline cache's lookup, is the cost: tens of milliseconds per pipeline on Adreno). DM_VK_NOPREWARM=1 turns it off.
#define PIPE_MAGIC 0x32455050u   // "PPE2"; the header also holds sizeof(pkey), so a changed key layout starts a new file
// debug_mode shifted the key's fields without changing its padded size; PPE1 prewarm records otherwise decoded as 76 colour targets and crashed Adreno at startup.
static FILE *g_prec;
static char g_prec_path[1024]; // immutable once prewarm_start publishes the writer
// The records are written by a thread of their own: a flush to the app's files folder (FUSE) took tens of milliseconds, and made under g_pipe_mu it held up the replay's
// pipeline lookups (a 66 ms frame with no pipeline built in it)
enum { PREC_Q = 512 };
static unsigned g_prec_dropped;
static pkey g_precq[PREC_Q]; static int g_precq_n, g_precw_on; static pthread_mutex_t g_precq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_precq_cv = PTHREAD_COND_INITIALIZER;
static void *pipe_record_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk pipe record"); static pkey b[PREC_Q];
    // Adapt the upstream record deduplication (shirai91/nx2android
    // 27d96e79a65e, MIT; NOTICE.md) without keeping full keys in RAM or
    // doing history I/O while holding the replay's pipeline lock.
    setpriority(PRIO_PROCESS,0,10);
    vk_history_index history={0};
    for (;;) {
        pthread_mutex_lock(&g_precq_mu); while (!g_precq_n) pthread_cond_wait(&g_precq_cv, &g_precq_mu);
        int n = g_precq_n; memcpy(b, g_precq, sizeof *b * (size_t)n); g_precq_n = 0; FILE *f = g_prec; pthread_mutex_unlock(&g_precq_mu);
        size_t written;
        int ok=1;
        if (!history.slots) {
            ok=vk_history_index_init(&history,f,sizeof *b,(64u<<20)/sizeof *b);
            if (ok) {
                size_t before=history.count;
                FILE *next=vk_history_compact(&history,f,g_prec_path);
                if (next) {
                    pthread_mutex_lock(&g_precq_mu);g_prec=next;pthread_mutex_unlock(&g_precq_mu);
                    fclose(f);f=next;
                    VKLOG("graphics pipeline history compacted: %zu -> %zu records",before,history.count);
                }
            }
        }
        if (!ok || !vk_history_append_unique(&history,f,b,(size_t)n,&written)) {
            pthread_mutex_lock(&g_precq_mu); g_prec = NULL; g_precq_n = 0; pthread_mutex_unlock(&g_precq_mu);
            vk_history_index_free(&history);
            fclose(f); VKLOG("[RED] graphics pipeline history index/write failed; recording disabled for this run"); return NULL;
        }
        if (history.count==history.max) {
            pthread_mutex_lock(&g_precq_mu);g_prec=NULL;g_precq_n=0;pthread_mutex_unlock(&g_precq_mu);
            vk_history_index_free(&history);fclose(f);
            VKLOG("graphics pipeline history reached 64 MiB limit; recording stopped");
            return NULL;
        }
    }
    return NULL;
}
static void pipe_record(const pkey *k) {   // (under g_pipe_mu: only queued here)
    if (k->alt || k->guest_filter > SP_BILINEAR) return;   // debug and guest reconstruction layouts are not prewarmable
    pthread_mutex_lock(&g_precq_mu);
    if (!g_prec) { pthread_mutex_unlock(&g_precq_mu); return; }
    if (!g_precw_on) {
        pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        int error = pthread_create(&t, &a, pipe_record_thread, NULL); pthread_attr_destroy(&a);
        if (error) { pthread_mutex_unlock(&g_precq_mu); VKLOG("[RED] graphics pipeline history worker could not start (%d)", error); return; }
        g_precw_on = 1;
    }
    if (g_precq_n < PREC_Q) g_precq[g_precq_n++] = *k;
    else { unsigned n = ++g_prec_dropped; if (!(n & (n-1))) VKLOG("[RED] graphics pipeline history queue full (%u records dropped)", n); }
    pthread_cond_signal(&g_precq_cv); pthread_mutex_unlock(&g_precq_mu);
}
static int g_pw_fd=-1; static size_t g_pw_n; static volatile size_t g_pw_next, g_pw_done;
// Untrusted persisted records must never reach the driver with an invalid
// sample count or missing vertex stage. Demand replay supplies its own key.
static inline int prewarm_record_sane(const pkey *k) {
    return k->key[0] && k->nattr<=16 && k->nbind<=17 && k->ncol<=8 &&
        k->samples && k->samples<=64 && !(k->samples&(k->samples-1)) &&
        !k->alt && k->guest_filter<=SP_BILINEAR;
}
// One speculative worker owns the read descriptor after successful startup.
// Positional reads never disturb the append-only writer.
static void prewarm_history_release(void) { if (g_pw_fd>=0) close(g_pw_fd); g_pw_fd=-1; g_pw_n=0; }
static void *prewarm_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk prewarm");
    setpriority(PRIO_PROCESS, 0, 10);   // below the game's threads: prewarm uses idle cores
    for (;;) {
        size_t i = __atomic_fetch_add(&g_pw_next, 1, __ATOMIC_RELAXED); if (i >= g_pw_n) break;
        pkey record, *k=&record;
        if (!vk_graphics_history_read(g_pw_fd,sizeof *k,g_pw_n,i,k)) {
            VKLOG("[RED] graphics prewarm history read failed at record %zu",i);break;
        }
        if (!prewarm_record_sane(k)) continue;
        vk_pkey_normalize(k, V.has_independent_blend);
        pthread_mutex_lock(&g_pipe_mu); int have = nvn_hm_get(&g_pipes, k) != NULL; pthread_mutex_unlock(&g_pipe_mu);
        if (have) continue;
        prewarm_wait();
        // Demand may have supplied this key while admission was closed.
        pthread_mutex_lock(&g_pipe_mu);
        int reserved=vk_pipe_reserve_locked(&g_pipes,k,VK_PIPE_BUILDING);
        pthread_mutex_unlock(&g_pipe_mu);
        if (!reserved) { vk_prewarm_release(&g_prewarm_admission); continue; }
        vkshader_t *stg[3] = {0}; int ok = 1;
        for (int s = 0; s < 3; s++) if (k->key[s] && !(s == 1 && k->raster_discard)) { stg[s] = vk_shader(k->key[s], s); if (!stg[s]) ok = 0; }
        VkPipeline p=(VkPipeline)VK_PIPE_FAILED;
        if(ok&&stg[0]) {
            VkDescriptorSetLayout dsl[5] = {0}; int nsets = 0;
            for (int s = 0; s < 3; s++) if (stg[s]) { dsl[stg[s]->set] = stg[s]->dsl; if (stg[s]->set + 1 > nsets) nsets = stg[s]->set + 1; }
            p=build_pipeline(k,vk_pipeline_layout(dsl,nsets),stg);
        }
        pthread_mutex_lock(&g_pipe_mu);
        // A failed speculative compile releases ownership for demand retry.
        if (!vk_pipe_finish_locked(&g_pipes,k,&g_pipe_ready,VK_PIPE_BUILDING,p,1) &&
            p && p!=(void *)1) vkDestroyPipeline(V.dev,p,NULL);
        pthread_mutex_unlock(&g_pipe_mu);
        vk_prewarm_release(&g_prewarm_admission);
        size_t d = __atomic_add_fetch(&g_pw_done, 1, __ATOMIC_RELAXED);
        if (d == g_pw_n || d % 500 == 0) VKLOG("prewarm: %zu of %zu pipelines", d, g_pw_n);
    }
    prewarm_history_release();
    return NULL;
}
static void prewarm_start(void) {
    const char *root = getenv("DM_ROOT"), *dir = getenv("DM_VK_PCACHE_DIR");
    if (!dir || !*dir) dir = root;
    if (!dir || !*dir) return;
    char path[1024], legacy[1024] = {0};
    int len = snprintf(path, sizeof path, "%s/vk_pipelines.bin", dir);
    if (len < 0 || (size_t)len >= sizeof path) return;
    if (root && *root) {
        len = snprintf(legacy, sizeof legacy, "%s/vk_pipelines.bin", root);
        if (len < 0 || (size_t)len >= sizeof legacy) legacy[0] = 0;
    }
    memcpy(g_prec_path,path,(size_t)strlen(path)+1);
    g_prec = vk_graphics_history_open(path, legacy, PIPE_MAGIC, (uint32_t)sizeof(pkey), NULL, &g_pw_n);
    if (!g_prec) VKLOG("[RED] graphics pipeline history unavailable: %s", path);
    if (!g_pw_n || getenv("DM_VK_NOPREWARM")) {
        VKLOG("prewarm: %zu pipelines recorded%s", g_pw_n, g_pw_n ? ", off (DM_VK_NOPREWARM)" : "");
        prewarm_history_release(); return;
    }
    g_pw_fd=dup(fileno(g_prec));
    if (g_pw_fd<0) {
        VKLOG("[RED] graphics prewarm read descriptor unavailable");
        prewarm_history_release();return;
    }
    // One graphics worker owns the read descriptor and competes for the
    // shared speculative slot with compute. Transfer only on success.
    VKLOG("prewarm: %zu recorded pipelines on 1 thread", g_pw_n);
    pthread_t t; pthread_attr_t a;
    int error=pthread_attr_init(&a);
    if (!error) {
        error=pthread_attr_setdetachstate(&a,PTHREAD_CREATE_DETACHED);
        if (!error) error=pthread_create(&t,&a,prewarm_thread,NULL);
        pthread_attr_destroy(&a);
    }
    if (error) {
        VKLOG("[RED] graphics prewarm worker could not start (%d)",error);
        prewarm_history_release();
    }
}
// ---- what each thread is building, for the crash dump. Issue #64: Super Mario Bros. Wonder crashed in the Adreno 750's shader compiler (libllvm-qgl.so, driver 512.762)
// at its title scene, with no log line to say which pipeline or which thread; and a pipeline that crashes is never recorded for the prewarm, so every run met it again.
// A slot per thread in a build: the crash dump prints each (the crashing thread's marked), with the shaders and the state that pick the driver's compile
#include "gfx_vk_compute_recovery.inc"
enum { NBUILD = 16 };
static struct { _Atomic int tid; volatile int phase; compute_fault fault; char what[400]; } g_build[NBUILD];   // phase 0: claimed, 1: making shader modules, 2: in the driver's pipeline compile
static int build_begin(void) {   // the slot, or -1 when all are taken (nothing noted)
    int me = gettid(); for (int i = 0; i < NBUILD; i++) { int z = 0; if (atomic_compare_exchange_strong(&g_build[i].tid, &z, me)) { g_build[i].phase = 0; g_build[i].fault.shader=0; return i; } }
    return -1;
}
static void build_end(int i) { if (i >= 0) { g_build[i].phase = 0; atomic_store(&g_build[i].tid, 0); } }
static void build_dump(void) {   // (the crash handler: no locks, no allocation)
    int me = gettid(), n = 0;
    for (int i = 0; i < NBUILD; i++) { int t = atomic_load(&g_build[i].tid); if (!t || !g_build[i].phase) continue; n++;
        if (t==me && g_build[i].phase==2) compute_fault_note(&g_build[i].fault);
        char nm[64]; crash_thread_name((unsigned)t, nm, sizeof nm);
        fprintf(stderr, "[dm] [vk] %s thread %#x '%s' was %s: %s\n", t == me ? "this (the crashing)" : "another", (unsigned)t, nm,
                g_build[i].phase == 1 ? "making its shader modules" : "in the driver's pipeline compile", g_build[i].what); }
    if (!n) fprintf(stderr, "[dm] [vk] no pipeline was being built\n");
}
static VkDescriptorSetLayout guest_flow_layout(void) {
    static VkDescriptorSetLayout layout;
    if (!layout) layout = vk_gsr2_create_replay_layout();
    return layout;
}

// Replay owns these layouts and their pipelines for the device
// lifetime. Keep the optional push constant off ordinary guest layouts.
// Extra descriptor set uses the same one-image layout as temporal replay.
// The normal submission descriptor pool owns the set until GPU retirement.
// Never modify the original guest set: it is needed by shader fallback.
static VkDescriptorSet guest_grid_set(VkImageView view) {
    if (!view) return VK_NULL_HANDLE;
    VkDescriptorSetLayout layout=guest_flow_layout();
    if (!layout) return VK_NULL_HANDLE;
    static VkSampler sampler;
    if (!sampler) {
        VkSamplerCreateInfo si={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter=VK_FILTER_LINEAR,.minFilter=VK_FILTER_LINEAR,
            .mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        if (vkCreateSampler(V.dev,&si,NULL,&sampler)) return VK_NULL_HANDLE;
    }
    VkDescriptorSet set=vk_alloc_set(layout);
    if (!set) return VK_NULL_HANDLE;
    VkDescriptorImageInfo image={sampler,view,VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,set,0,0,1,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&image};
    vkUpdateDescriptorSets(V.dev,1,&write,0,NULL);
    return set;
}

static VkDescriptorSetLayout guest_staged_layout(void) {
    static VkDescriptorSetLayout layout;
    if (!layout) {
        VkDescriptorSetLayoutBinding bindings[] = {
            {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT},
            {1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        };
        VkDescriptorSetLayoutCreateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            NULL,0,2,bindings};
        if (vkCreateDescriptorSetLayout(V.dev,&info,NULL,&layout)) return VK_NULL_HANDLE;
    }
    return layout;
}

static VkPipelineLayout guest_spatial_layout(const VkDescriptorSetLayout guest[2], int temporal) {
    VkDescriptorSetLayout sets[3] = {guest[0], guest[1]};
    if (temporal && !(sets[2] = temporal == 2 ? guest_staged_layout() : guest_flow_layout())) return VK_NULL_HANDLE;
    static nvn_hmap layouts = {.klen = sizeof sets};
    VkPipelineLayout layout = nvn_hm_get(&layouts, sets);
    if (!layout) {
        VkPushConstantRange constants = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 3 * sizeof(float)};
        VkPipelineLayoutCreateInfo info = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            NULL, 0, temporal ? 3 : 2, sets, 1, &constants};
        if (vkCreatePipelineLayout(V.dev, &info, NULL, &layout) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        nvn_hm_put(&layouts, sets, layout);
    }
    return layout;
}

static VkShaderModule guest_spatial_module(int temporal) {
    // Spatial variants are built on replay. Their specialized pipeline
    // layouts are excluded from background requests and persistent prewarm.
    static VkShaderModule module[3];
    static int attempted[3];
    if (!attempted[temporal]) {
        attempted[temporal] = 1;
        VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            NULL, 0,
            temporal == 2 ? sizeof guest_staged_frag_spv : temporal ? sizeof guest_temporal_frag_spv : sizeof guest_spatial_frag_spv,
            temporal == 2 ? guest_staged_frag_spv : temporal ? guest_temporal_frag_spv : guest_spatial_frag_spv};
        VkShaderModule created = VK_NULL_HANDLE;
        if (vkCreateShaderModule(V.dev, &info, NULL, &created) == VK_SUCCESS) module[temporal] = created;
    }
    return module[temporal];
}

// Use the pipeline's actual Vulkan attachment formats, including overridden views.
static int fragment_attachment_class(VkFormat fmt) {
    switch(fmt) {
    case VK_FORMAT_R8_UINT:
    case VK_FORMAT_R8G8_UINT:
    case VK_FORMAT_R8G8B8_UINT:
    case VK_FORMAT_B8G8R8_UINT:
    case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_B8G8R8A8_UINT:
    case VK_FORMAT_A8B8G8R8_UINT_PACK32:
    case VK_FORMAT_A2R10G10B10_UINT_PACK32:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:
    case VK_FORMAT_R16_UINT:
    case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R16G16B16_UINT:
    case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R32G32_UINT:
    case VK_FORMAT_R32G32B32_UINT:
    case VK_FORMAT_R32G32B32A32_UINT:
        return 1;
    case VK_FORMAT_R8_SINT:
    case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R8G8B8_SINT:
    case VK_FORMAT_B8G8R8_SINT:
    case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_B8G8R8A8_SINT:
    case VK_FORMAT_A8B8G8R8_SINT_PACK32:
    case VK_FORMAT_A2R10G10B10_SINT_PACK32:
    case VK_FORMAT_A2B10G10R10_SINT_PACK32:
    case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R16G16B16_SINT:
    case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R32G32_SINT:
    case VK_FORMAT_R32G32B32_SINT:
    case VK_FORMAT_R32G32B32A32_SINT:
        return 2;
    default: return 0;
    }
}
static VkPipeline build_pipeline(const pkey *k, VkPipelineLayout layout, vkshader_t *const stg_in[3]) {
    return build_pipeline_mode(k,layout,stg_in,0);
}
static VkPipeline build_pipeline_mode(const pkey *k, VkPipelineLayout layout, vkshader_t *const stg_in[3],int cache_only) {
    VkShaderModule guest_fragment = VK_NULL_HANDLE;
    if (k->guest_filter == SP_BILINEAR)
        guest_fragment = vk_shader_guest_bilinear(stg_in[1]);
    else if (k->guest_filter == SP_FSR1 || k->guest_filter == SP_SGSR1 || k->guest_filter == SP_SGSR2 ||
             k->guest_filter == SP_GUEST_GRID_BILINEAR || k->guest_filter == SP_GUEST_STAGED_FSR)
        guest_fragment = guest_spatial_module(k->guest_filter == SP_GUEST_STAGED_FSR ? 2 : k->guest_filter == SP_SGSR2);
    if (k->guest_filter && !guest_fragment) return (VkPipeline)1;
    // The translator's dual-source lowering is defined for target zero.
    // A missing second output is undefined, not a usable base-module fallback.
    for (uint32_t i=0;i<k->ncol;i++) {
        if (vk_pkey_secondary_blend(k,i) && (!V.has_dual_src_blend || !V.props.limits.maxFragmentDualSrcAttachments ||
            i!=0 || !k->dual || !stg_in[1] || guest_fragment || (k->debug_mode&1))) {
            VKRED_ONCE(191,"unsupported dual-source blend state; refused invalid graphics pipeline");
            return (VkPipeline)1;
        }
    }
    // DM_VK_PIPE_LOG: one line per pipeline built, with the state that decides how a material is drawn (shaders, cull/front, depth test/write/func,
    // colour formats, blend). For a game where some materials render wrong and others do not, the lines of the wrong material name the state to compare.
    { static int on = -1; if (on < 0) on = getenv("DM_VK_PIPE_LOG") ? atoi(getenv("DM_VK_PIPE_LOG")) : 0;
      if (on > 0) { static int n; if (n++ < 600)
        VKLOG("pipeline %d: shaders %016llx %016llx %016llx topo %u cull %u front %u mode %u depth test %u write %u func %u stencil %u | colour targets %u (formats %u %u %u %u) depth format %u | samples %u a2c %u blend %u logic %u/%u | attrs %u binds %u",
              n, (unsigned long long)k->key[0], (unsigned long long)k->key[1], (unsigned long long)k->key[2], k->topo, k->cull, k->front, k->mode,
              k->dt, k->dw, k->df, k->st, k->ncol, k->cfmt[0], k->cfmt[1], k->cfmt[2], k->cfmt[3], k->dfmt, k->samples, k->a2c, k->blend_en, k->logic_en, k->logic_op, k->nattr, k->nbind); } }
    VkPipeline p; vkshader_t *stg[3] = {stg_in[0], stg_in[1], stg_in[2] ? vk_shader_gs_topo(stg_in[2], (VkPrimitiveTopology)k->topo) : NULL};
    int bs = build_begin();
    if (bs >= 0) { snprintf(g_build[bs].what, sizeof g_build[bs].what, "graphics pipeline, shaders %016llx %016llx %016llx; topology %u, polygon mode %u, samples %u, "
            "%u colour targets (formats %u %u %u %u), depth format %u; raster discard %u, fragment depth variant %u, dual source %u, transform feedback %d, logic op %u, "
            "vertex attributes %u in %u bindings, integer-texel views %#llx/%#llx %#llx/%#llx, alternative code %u",
            (unsigned long long)k->key[0], (unsigned long long)k->key[1], (unsigned long long)k->key[2], k->topo, k->mode, k->samples, k->ncol, k->cfmt[0], k->cfmt[1], k->cfmt[2], k->cfmt[3],
            k->dfmt, k->raster_discard, k->fdz, k->dual, stg[0] ? stg[0]->xfb : 0, k->logic_en ? k->logic_op : 0, k->nattr, k->nbind,
            (unsigned long long)k->um[0], (unsigned long long)k->im[0], (unsigned long long)k->um[1], (unsigned long long)k->im[1], k->alt); g_build[bs].phase = 1; }
    VkPipelineShaderStageCreateInfo ss[3]; uint32_t ns = 0;
    VkShaderStageFlagBits fl[3] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_GEOMETRY_BIT};
    // the outputs each stage must declare for the next (vk_shader_module): vertex → geometry or fragment, geometry → fragment
    const vkshader_t *fs = stg[1] && !k->raster_discard ? stg[1] : NULL; uint32_t xo[3] = {0};
    if (stg[0]) xo[0] = (stg[2] ? stg[2]->in_locs : fs ? fs->in_locs : 0) & ~stg[0]->out_locs;
    if (stg[2]) xo[2] = (fs ? fs->in_locs : 0) & ~stg[2]->out_locs;
    uint32_t fu = 0, fi = 0;
    if (fs && !guest_fragment && !(k->debug_mode & 1)) for (uint32_t a = 0; a < k->ncol && a < 8; ++a) {
        if (!(fs->out_locs & (1u << a))) continue;
        int c = fragment_attachment_class(k->cfmt[a]);
        if (c == 1) fu |= 1u << a; else if (c == 2) fi |= 1u << a;
    }
    // Apply the transform only at the last rasterizing stage. Captured
    // transform-feedback positions must remain in guest coordinates.
    int last=stg[2]?2:0;
    unsigned pos=k->raster_discard?0:k->clip_neg1&(V.has_depth_clip_ctl?0x1ffeu:0x1fffu);
    if (pos && stg[last] && stg[last]->xfb) {
        VKRED_ONCE(81,"viewport transform unavailable on transform-feedback output");
        pos=0;
    }
    for (int i=0;i<3;i++) if (stg[i] && !(i==1 && k->raster_discard)) {
        int variant=i==1 ? (k->fdz?1:0)|(k->dual?2:0)|(int)(fu<<8)|(int)(fi<<16) :
            i==last?(int)(pos<<2):0;
        unsigned outputs=k->alt && !k->um[i] && !k->im[i] && !k->r32[i] && !xo[i]?1u<<31:xo[i];
        ss[ns++]=(VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            vk_sg_pin(fl[i],NULL),0,fl[i],vk_shader_module(stg[i],k->um[i],k->im[i],k->r32[i],outputs,variant),"main",NULL};
    }
    for (uint32_t i = 0; i < ns; ++i) if (!ss[i].module) { build_end(bs); return (VkPipeline)1; }
    VkSpecializationMapEntry guest_mode = {0, 0, sizeof k->guest_filter};
    VkSpecializationInfo guest_spec = {1, &guest_mode, sizeof k->guest_filter, &k->guest_filter};
    if (guest_fragment) {
        for (uint32_t i = 0; i < ns; ++i) {
            if (ss[i].stage != VK_SHADER_STAGE_FRAGMENT_BIT) continue;
            ss[i].module = guest_fragment;
            if (k->guest_filter == SP_FSR1 || k->guest_filter == SP_SGSR1 ||
                k->guest_filter == SP_GUEST_GRID_BILINEAR) ss[i].pSpecializationInfo = &guest_spec;
        }
    }
    int flat = (int)k->debug_mode;
    if (!fs) flat = 0;
    if (flat & 1) {   // DM_VK_X_FLAT_VS: the fragment stage becomes flatdbg.frag
        static VkShaderModule fm; if (!fm) { VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof flatdbg_frag_spv, flatdbg_frag_spv}; VKCHK(vkCreateShaderModule(V.dev, &mi, NULL, &fm)); }
        for (uint32_t i = 0; i < ns; i++) if (ss[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) ss[i].module = fm;
    }
    if (flat) { static int n; if (n++ < 12) VKLOG("debugging: vertex shader %016llx with fragment %016llx: mode %d (1 magenta, 2 no depth test, 4 no blending); %u colour targets, blending %#x (target 0: src %u dst %u op %u, alpha src %u dst %u op %u, write mask %#x), depth test %u write %u func %u",
        (unsigned long long)stg[0]->key, (unsigned long long)fs->key, flat, k->ncol, k->blend_en, k->bl[0].src, k->bl[0].dst, k->bl[0].eq, k->bl[0].srca, k->bl[0].dsta, k->bl[0].eqa, k->wmask[0], k->dt, k->dw, k->df); }
    VkVertexInputAttributeDescription ad[16]; VkVertexInputBindingDescription bd[17]; VkVertexInputBindingDivisorDescriptionEXT dd[17]; uint32_t ndd = 0;
    for (uint32_t i = 0; i < k->nattr; i++) ad[i] = (VkVertexInputAttributeDescription){k->attr[i].loc, k->attr[i].binding, (VkFormat)k->attr[i].fmt, k->attr[i].off};
    for (uint32_t i = 0; i < k->nbind; i++) { bd[i] = (VkVertexInputBindingDescription){k->bind[i].binding, k->bind[i].stride, (VkVertexInputRate)k->bind[i].rate};
        if (k->bind[i].rate && k->bind[i].divisor > 1) {
            if (V.has_divisor) dd[ndd++] = (VkVertexInputBindingDivisorDescriptionEXT){k->bind[i].binding, k->bind[i].divisor};
            else VKRED_ONCE(176, "vertex stream stepping per %u instances on a device without vertexAttributeInstanceRateDivisor: read per instance", k->bind[i].divisor); } }
    VkPipelineVertexInputDivisorStateCreateInfoEXT dvs = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT, NULL, ndd, dd};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, ndd ? &dvs : NULL, 0, k->nbind, bd, k->nattr, ad};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, (VkPrimitiveTopology)k->topo, k->restart};
    VkPipelineViewportDepthClipControlCreateInfoEXT dcc = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, NULL, k->clip_neg1&1u};
    VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, (k->clip_neg1&1u) && V.has_depth_clip_ctl ? &dcc : NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, k->depth_clamp & 1, k->raster_discard,
        k->mode == 0 ? VK_POLYGON_MODE_POINT : k->mode == 1 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL, k->cull, k->front ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE,
        k->bias_en, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, (VkSampleCountFlagBits)k->samples, 0, 0, NULL, k->a2c, 0};
    if (flat & 8) ms.alphaToCoverageEnable = 0;
    if (flat & 16) rs.depthBiasEnable = 0;
    VkStencilOpState sf = {sop(k->sfail[0]), sop(k->szpass[0]), sop(k->szfail[0]), cmpop(k->sf[0]), 0xff, 0xff, 0}, sb = {sop(k->sfail[1]), sop(k->szpass[1]), sop(k->szfail[1]), cmpop(k->sf[1]), 0xff, 0xff, 0};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0, k->dt, k->dt && k->dw, cmpop(k->df), 0, k->st, sf, sb, 0, 1};
    ds.depthBoundsTestEnable = V.has_depth_bounds && (k->depth_clamp & 2) && !(flat & (2 | 32));
    if (flat & 2) { ds.depthTestEnable = ds.depthWriteEnable = ds.stencilTestEnable = 0; }
    if (flat & 32) ds.depthTestEnable = ds.depthWriteEnable = 0;
    if (flat & 64) ds.stencilTestEnable = 0;
    VkPipelineColorBlendAttachmentState cba[8];
    for (uint32_t i = 0; i < k->ncol; i++) {
        int blend = ((k->blend_en >> i) & 1) && !(flat & 4);
        // Even ignored factors must be legal on this Vulkan device.
        // Never emit stale SRC1 factors for a disabled attachment.
        if (!blend) cba[i] = (VkPipelineColorBlendAttachmentState){VK_FALSE,
            VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
            VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
            (flat & 4) ? 0xfu : k->wmask[i]};
        else cba[i] = (VkPipelineColorBlendAttachmentState){VK_TRUE, bfac(k->bl[i].src), bfac(k->bl[i].dst), bop(k->bl[i].eq),
            bfac(k->bl[i].srca), bfac(k->bl[i].dsta), bop(k->bl[i].eqa), k->wmask[i]};
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, k->logic_en, (VkLogicOp)k->logic_op, k->ncol, cba, {0, 0, 0, 0}};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                            VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_LINE_WIDTH,
                            VK_DYNAMIC_STATE_DEPTH_BOUNDS};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0,
        sizeof dyn / sizeof *dyn - !ds.depthBoundsTestEnable, dyn};
    VkFormat cf[8]; for (uint32_t i = 0; i < k->ncol; i++) cf[i] = (VkFormat)k->cfmt[i];
    VkFormat df = (VkFormat)k->dfmt;
    int has_stencil = fmt_has_stencil(df);
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, k->ncol, cf, df == VK_FORMAT_S8_UINT ? VK_FORMAT_UNDEFINED : df, has_stencil ? df : VK_FORMAT_UNDEFINED};
    VkRenderPass prp = rp_on() ? rp_compat(k->ncol, k->cfmt, k->dfmt, k->samples) : VK_NULL_HANDLE;   // with render passes, pipelines are made against a compatible one
    if (!prp && !V.has_dynrender) { build_end(bs); return (VkPipeline)1; }   // no compatible render pass and no dynamic rendering: no valid pipeline (pass_commit skips such passes)
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, prp ? NULL : &rci, 0, ns, ss, &vi, &ia, NULL, &vs, &rs, &ms, &ds, &cb, &dy, layout, prp, 0, VK_NULL_HANDLE, -1};
    if (cache_only) ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    if (bs >= 0) g_build[bs].phase = 2;
    VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &p);
    build_end(bs);
    if (cache_only && r==VK_PIPELINE_COMPILE_REQUIRED) return VK_NULL_HANDLE;
    if (r==VK_SUCCESS) vk_pipeline_cache_changed();
    static uint64_t n; uint64_t c = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (r) { LOG("[RED] [vk] graphics pipeline failed (%d): shaders %016llx %016llx %016llx", r, (unsigned long long)k->key[0], (unsigned long long)k->key[1], (unsigned long long)k->key[2]); p = (VkPipeline)1; }
    else if (c % 200 == 0) VKLOG("%llu graphics pipelines", (unsigned long long)c);
    __atomic_add_fetch(&g_vkst.pipes_built, 1, __ATOMIC_RELAXED);
    return p;   // (VkPipeline)1 = failed
}

// ---------------- descriptors ----------------
static uint64_t c2_handle(int st, int64_t off) {   // the driver's handle table c2, as dmsh_build.py lays it out
    if ((unsigned)st >= 6) return 0;
    if (off >= 0x20 && off < 0x120) return S.tex[st][(off - 0x20) / 8];
    if (off >= 0x120 && off < 0x160) return S.img[st][(off - 0x120) / 8];
    if (off >= 0x168 && off < 0x568) return S.tex[st][128 + (off - 0x168) / 8];
    if (off >= 0x568 && off < 0x968) return S.samp[st][(off - 0x568) / 8];
    return 0;
}
// nxnative shader_cpu_ready/uniform_ready: finish CPU-decoded descriptor
// dependencies before this command can allocate scratch or descriptor sets.
static void cpu_ready(uint64_t addr, uint64_t size) {
    if (vk_replay_failure() || !g_vk_cpu_ready || !size || addr > UINT64_MAX - size) return;
    for (int i = 0; S.pass_open && g_lin_back && (g_pass_draws || P_cleared || P_color_cleared) && i < S.ncol && i < 8; i++) {
        const tex_t *t = S.rt_has_col[i] ? &S.rt_col[i] : NULL;
        if (!t || !t->mem || !(t->d.flags & NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) continue;
        uint64_t base = (uintptr_t)t->mem;
        if (addr < base ? base - addr < size : addr - base < t->L.size) { vk_end_pass(); break; }
    }
    vk_cpu_ready(addr, size);
}
static void uniform_ready(int stage, int reg, int64_t off, uint32_t count) {
    if (stage < 0 || stage >= 6 || reg < 0 || reg >= 16 || off < 0 || !count) return;
    const p_bind_buf *u = &S.ubo[stage][reg];
    uint64_t extent = u->size ? u->size : 4;   // target ubo_word treats size zero as one word
    if (!u->addr || (uint64_t)off >= extent || u->addr > UINT64_MAX - (uint64_t)off) return;
    // ubo_word reads only complete 32-bit handles; padding and truncated
    // final words are not CPU dependencies.
    uint64_t remaining = extent - (uint64_t)off;
    if (remaining < 4 || vk_replay_failure() || !g_vk_cpu_ready) return;
    uint64_t available = (remaining - 4) / 8 + 1;
    if (count > available) count = (uint32_t)available;
    uint64_t size = 8ull * (count - 1) + 4;
    uint64_t addr = u->addr + (uint64_t)off;
    if (addr > UINT64_MAX - size) return;
    // Pending linear attachment stores retain the original conservative
    // pass-ending check; only ordinary buffer writers use the sparse scan.
    if (count == 1 || (S.pass_open && g_lin_back && (g_pass_draws || P_cleared || P_color_cleared)))
        cpu_ready(addr, size);
    else vk_cpu_ready_words(addr, count);
}
static void shader_cpu_ready(vkshader_t *s, int stage) {
    if (!s || !g_vk_cpu_ready || !(vk_descriptor_traits_get(&s->desc_traits,s->b,s->nbind)&VK_DESC_CPU_READY)) return;
    if (!(S.pass_open && g_lin_back && (g_pass_draws || P_cleared || P_color_cleared)) &&
        !vk_cpu_has_pending_writes()) return;
    for (int i = 0; i < s->nbind; i++) {
        const dmsv_bind *b = &s->b[i];
        if (b->kind == RK_TEX_UBO || b->kind == RK_TBUF_UBO || b->kind == RK_IMG_UBO)
            uniform_ready(stage, b->reg, b->off, b->count ? b->count : b->kind == RK_TEX_UBO ? 32 : 1);
        if (b->kind == RK_SBUF_UBO) {
            if (stage < 0 || stage >= 6 || b->reg < 0 || b->reg >= 16 || b->off < 0) continue;
            const p_bind_buf *u = &S.ubo[stage][b->reg];
            uint64_t extent = u->size ? u->size : 4;
            if (u->addr && extent >= 4 && (uint64_t)b->off <= extent - 4 && u->addr <= UINT64_MAX - (uint64_t)b->off - 8)
                cpu_ready(u->addr + b->off, extent - (uint64_t)b->off >= 8 ? 8 : 4);
        }
        if (b->samp == RS_UBO) uniform_ready(stage, b->samp_arg & 0xff, b->samp_arg >> 8, 1);
    }
}
static void graphics_cpu_ready(void) { for (int st = 0; st < 3; st++) shader_cpu_ready(S.sh[st], st); }
static uint32_t ubo_word(int st, int reg, int64_t off) {
    const p_bind_buf *u = (unsigned)st < 6 && (unsigned)reg < 16 ? &S.ubo[st][reg] : NULL; uint32_t v = 0;
    if (!u || !u->addr || off < 0) return 0;
    uint64_t extent=u->size ? u->size : 4, pos=(uint64_t)off;
    if (extent<4 || pos>extent-4 || pos>UINT64_MAX-4 || u->addr>UINT64_MAX-pos-4) return 0;
    uint64_t addr=u->addr+pos;
#ifdef __ANDROID__
    int vk_su_word(uint64_t,uint64_t,uint64_t,uint32_t *);
    if ((unsigned)st<2 && vk_su_word(u->addr,u->size,pos,&v)) return v;
#endif
    if (vk_pool_of(addr,4)) vk_ubd_read(addr,4,(uint8_t *)&v);
    return v;
}
// Resolve guest-local handles read from memory using the same executing
// pool namespace as direct and deferred bindings.
int nvn_dpool_base(const void *pool, int tex);
static uint64_t mem_handle(uint64_t h) {
    return vk_pool_local_handle(h,S.pool_tex_base,S.pool_samp_base);
}
static uint64_t texel_handle(int st, const dmsv_bind *b) {
    if (b->kind == RK_TBUF) return vk_tex_slot_handle(S.tex[st], S.img[st], (unsigned)b->reg);
    if (b->kind == RK_IMG_TBUF) return b->reg >= 0 && b->reg < 32 ? S.img[st][b->reg] : 0;
    return mem_handle(ubo_word(st, b->reg, b->off));
}

extern uint64_t g_tex_gen;
uint32_t vk_pool_gen(void);
static struct {
    VkBufferView views[96];
    uint64_t serial[96];
    int have_snapshot;
} g_texel_snapshots[6];
static struct { uint64_t epoch, tex; uint32_t pool; int tid; } g_texel_direct[6][96];

static void texel_snapshots(int st, vkshader_t *s) {
    g_texel_snapshots[st].have_snapshot = 0;
    if (!s || !(vk_descriptor_traits_get(&s->desc_traits,s->b,s->nbind)&VK_DESC_TEXEL_SNAPSHOT)) return;
    for (int i = 0; i < s->nbind && i < 96; i++) {
        const dmsv_bind *b = &s->b[i];
        if (b->kind != RK_TBUF && b->kind != RK_TBUF_UBO) continue;
        g_texel_snapshots[st].views[i] = VK_NULL_HANDLE;
        int tid = vk_host_tid(texel_handle(st, b));
        if (!tid) continue;
        uint64_t gen = __atomic_load_n(&g_tex_gen, __ATOMIC_ACQUIRE);
        uint32_t pool = vk_pool_gen();
        if (g_texel_direct[st][i].tid == tid && g_texel_direct[st][i].epoch == g_set_epoch &&
            g_texel_direct[st][i].tex == gen && g_texel_direct[st][i].pool == pool) continue;
        const view_t *v;
        const tex_t *t;
        if (vk_tex_by_id(tid, &v, &t) && t && t->d.target == NVN_TEXTURE_TARGET_BUFFER) {
            int direct = 0;
            VkBufferView view = vk_tbuf_snapshot(t, &direct);
            g_texel_snapshots[st].views[i] = view;
            g_texel_snapshots[st].serial[i] = t->serial;
            g_texel_snapshots[st].have_snapshot |= view != VK_NULL_HANDLE;
            if (direct) g_texel_direct[st][i] = (typeof(g_texel_direct[st][i])){g_set_epoch, gen, pool, tid};
        }
    }
}
static uint32_t g_dispatch[3], g_draw_binst;
#define SB_ALIGN 256   // storage buffers are bound from this boundary below their address (dm/android/tools/shader_vk.py SB_ALIGN, which the shaders were translated for)
static void drv_segment(int st, int bank, uint8_t *d, int dyn) {
    memset(d, 0, 0x1000);
    if (bank == 0) {
        int base = st == 0 ? 0x110 : st == 5 ? 0x310 : st == 1 ? 0x510 : -1;
        if (base >= 0) for (int r = 0; r < 16; r++) { uint64_t a = S.ssbo[st][r].addr; uint32_t n = (uint32_t)S.ssbo[st][r].size; memcpy(d + base + 16 * r, &a, 8); memcpy(d + base + 16 * r + 8, &n, 4); }
        if (st != 5) { const float mp = 2047.0f; memcpy(d + 0x610, &mp, 4); memcpy(d + 0x644, &g_draw_binst, 4); }
        else { memcpy(d + 0x200, g_dispatch, 12); for (int r = 0; r < 16; r++) { uint64_t a = S.ubo[5][r].addr; uint32_t n = (uint32_t)S.ubo[5][r].size; memcpy(d + 0x210 + 16 * r, &a, 8); memcpy(d + 0x210 + 16 * r + 8, &n, 4); } }
    } else if (!dyn) {
        // Host-only extended IDs must never become shader-visible C2 words.
        for (int r=0; r<32; ++r) {
            uint64_t v=vk_pool_c2_word(S.tex[st][r],S.raw_tex[st][r]);
            memcpy(d+0x20+8*r,&v,8);
        }
        for (int r=0; r<8; ++r) {
            uint64_t v=vk_pool_c2_word(S.img[st][r],S.raw_img[st][r]);
            memcpy(d+0x120+8*r,&v,8);
        }
        for (int r=0; r<128; ++r) {
            uint64_t v=vk_pool_c2_word(S.tex[st][128+r],S.raw_tex[st][128+r]);
            memcpy(d+0x168+8*r,&v,8);
            v=vk_pool_c2_word(S.samp[st][r],S.raw_samp[st][r]);
            memcpy(d+0x568+8*r,&v,8);
        }
    } else {
        // Slot-index handles only for profiles declaring tex_dyn_slots.
        for (int r = 0; r < 8; r++) { uint32_t h = (uint32_t)vk_pool_c2_word(S.img[st][r],S.raw_img[st][r]); memcpy(d + 0x120 + 8*r, &h, 4); }
        for (int r = 0; r < 32; r++) { uint64_t h = S.tex[st][r]; uint32_t v = h ? (uint32_t)r | (vk_host_sid(h) ? (uint32_t)r << 20 : 0) : 0; memcpy(d + 0x20 + 8*r, &v, 4); }
        for (int r = 0; r < 128; r++) {
            uint32_t v = S.tex[st][128+r] ? (uint32_t)r : 0; memcpy(d + 0x168 + 8*r, &v, 4);
            v = S.samp[st][r] ? (uint32_t)r << 20 : 0; memcpy(d + 0x568 + 8*r, &v, 4);
        }
    }
}
// vk_samp_by_id without the registry lock: key the replay-local memo by registration generation, historical bind sequence and nearest mode. A 32-slot texture array took the lock
// per slot, a lock the game thread takes for every texture it registers (DM_NVN_ASYNC). VkSamplers are never destroyed, so a kept handle stays valid
extern uint64_t g_samp_gen;
static VkSampler samp_cached(int sid, uint64_t seq, int nearest) {
    if (sid <= 0) return VK_NULL_HANDLE;
    VkSampler vk_samp_by_id_nearest(int sid), vk_samp_at(int sid, uint64_t seq, int nearest, char *description, size_t size, int *guest_caps);
    enum { SC = 1024 };
    static struct { uint64_t gen, seq; int sid; VkSampler s; } c[2][SC];
    unsigned k = ((unsigned)sid * 2654435761u ^ (unsigned)seq ^ (unsigned)(seq >> 32)) % SC;
    typeof(c[0][0]) *e = &c[!!nearest][k];
    uint64_t g = __atomic_load_n(&g_samp_gen, __ATOMIC_ACQUIRE);
    if (e->gen == g && e->sid == sid && e->seq == seq && e->s) return e->s;
    VkSampler s = seq ? vk_samp_at(sid, seq, nearest, NULL, 0, NULL) :
                        nearest ? vk_samp_by_id_nearest(sid) : vk_samp_by_id(sid);
    if (s) *e = (typeof(*e)){g, seq, sid, s};
    return s;
}
static uint64_t g_tex_sseq;   // stage_set: the bind count of the texture slot being collected (0 for handles read from memory)
static VkSampler samp_for(int st, const dmsv_bind *b, uint64_t texh, int nearest, unsigned element) {   // nearest: its unfiltered twin (integer views)
    int sid = 0; uint64_t seq = 0;
    switch (b->samp) {
    case RS_TEX: sid = vk_host_sid(texh); seq = g_tex_sseq; break;
    case RS_SLOT: sid = b->samp_arg >= 0 && b->samp_arg < 128 ? vk_host_sid(S.samp[st][b->samp_arg]) : 0; seq = sid ? S.samp_sseq[st][b->samp_arg] : 0; break;
    case RS_ID: sid = b->samp_arg; break;
    case RS_UBO: sid = vk_host_sid(mem_handle(ubo_word(st, b->samp_arg & 0xff, b->samp_arg >> 8) & ~0xfffffull)); break;
    default: break;
    }
    VkSampler vk_samp_by_id_nearest(int sid), vk_samp_at(int sid, uint64_t seq, int nearest, char *description, size_t size, int *guest_caps);
    if (!g_samp_snap) seq = 0;   // keep exact bind sequence: a registration can race a live lookup
    VkSampler s;
    int guest = st == 1 && b->binding == 1 && !element && g_guest_filter_check;
    int collect = st < 3 && g_input_collect_descriptors;
    if (collect || guest) {
        char description[240];
        s = vk_samp_at(sid, seq, nearest, collect ? description : NULL, sizeof description,
                       guest ? &g_guest_sampler_caps : NULL);
        if (collect) input_capture_descriptor("graphics-sampler", st, b->binding, element,
                                 (VkDescriptorBufferInfo){0}, description);
    } else s = samp_cached(sid, seq, nearest);
    if (g_pd_state==1 && g_pd_full && !g_sc.metadata_only && st==1 &&
        S.sh[1] && (vk_pd_lighting(S.sh[1]->key)&0xffffu) && g_sc.rows<SC_ROWS) {
        // Describe the registration at the bind sequence without changing
        // sampler selection or replacing a cache hit.
        void vk_samp_describe_at(int,uint64_t,char *,size_t);
        char description[320], status[416];
        vk_samp_describe_at(sid,seq,description,sizeof description);
        snprintf(status,sizeof status,"forced_nearest=%d;dummy=%d;seq=%llu;%s",
            nearest,!s,(unsigned long long)seq,description);
        surface_binding_t row=surface_binding(NULL,VK_NULL_HANDLE,VK_FORMAT_UNDEFINED,
            (VkImageSubresourceRange){0},b->binding,st,S.sh[1]->key);
        row.element=element;
        if (S.pass_open==2) ++row.pass;
        surface_usage("lighting-sampler",&row,-1,-1,NULL,status);
    }
    static int nsl; if (g_tracing || (g_x_logfs && S.sh[1] && S.sh[1]->key == g_x_logfs && nsl++ < 60)) { char d[256]; void vk_samp_describe_at(int sid, uint64_t seq, char *out, size_t n); vk_samp_describe_at(sid, seq, d, sizeof d); VKLOG("  %sbinding %d: %s (texture handle %#llx, present %llu, pass %d, thread %d)", g_tracing ? "" : "logfs ", b->binding, d, (unsigned long long)texh, (unsigned long long)g_tex_frame, g_sub_pass - 1, (int)gettid()); }
    return s ? s : nearest ? vk_dummy_sampler_nearest() : vk_dummy_sampler();
}
// texture views by ID within a submission: a draw's texture arrays (32 slots) looked every slot up again, each through the registry's and the view table's
// locks (NEO: about 2 ms a frame). An entry holds while no texture ID is registered again and no view is dropped (g_tex_gen)
enum { TVC = 4096 };
static struct { uint64_t epoch, gen; int tid, dim, arr, ms, num, sc; VkImageView v; vkimg_t *im; } g_tvc[TVC];
// what a view's texels are, as gfx_vk_shader.c's integer-texel variants need it: 0 float, 1 uint (unsigned integer formats, a stencil), 2 int
static int view_num(const tex_t *t, const view_t *v) {
    const vkfmt_t *f = vk_fmt(v && v->set_format ? v->format : t->d.format); if (!f) return 0;
    if (f->depth || f->stencil) return vk_view_selects_stencil(f, t, v);
    return f->is_int ? (f->is_sint ? 2 : 1) : 0;
}
// the integer class a storage image binding's shader declares, from the SPIR-V image format the translator recorded (dmsv_bind.fmt, shader_vk.py): 1 uint, 2 sint,
// 0 float or none declared (the format 0, Unknown, is left alone)
static int img_fmt_cls(uint8_t f) {
    switch (f) {
    case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37: case 38: case 39: case 40: return 1;   // Rgba32ui .. R64ui
    case 21: case 22: case 23: case 24: case 25: case 26: case 27: case 28: case 29: case 41: return 2;           // Rgba32i .. R8i, R64i
    }
    return 0;
}
// Compute stores need the same writer sequence as attachment and copy
// writes. A previously written image may be sampled in this dispatch's set.
// A producer can still be inside the current render pass. Its final
// certificate is not available until vk_end_pass records the stores.
static void plain_alias_pending_sample(vkimg_t *im) {
    if (!im || (!im->plain_alias_layout.bpb && !im->novl) || !im->pool || im->size <= 0 || !S.pass_open) return;
    unsigned written = P_color_cleared | (S.pass_open == 1 ? P_color_drawn : 0);
    for (unsigned i = 0; i < P_ri.colorAttachmentCount && i < 8; ++i) {
        vkimg_t *p = P_att[i].im;
        if (!(written & (1u << i)) || !P_ca[i].imageView || !p || p == im ||
            p->pool != im->pool || p->off != im->off || p->size != im->size) continue;
        if (im->plain_alias_layout.bpb && p->plain_alias_layout.bpb) {
            vk_tex_plain_alias_request(im);
            return;
        }
        if (im->novl && vk_tex_bc_alias_request_pair(p,im)) return;
    }
}
static vkimg_t *g_compute_images[96];
static unsigned g_compute_image_count;
static int g_compute_image_overflow;
static void note_storage_image(int stage, vkimg_t *im) {
    if (!im) return;
    // A descriptor may write after the clear, even when the image was
    // already resolved by the view cache or the compute write list is full.
    im->guest_clear_write = 0;
    if (stage != 5) {
        im->gpu_w = 1;
        vk_tex_plain_alias_storage_hazard(im);
        return;
    }
    if (vk_tex_plain_alias_enabled()) {
        for (unsigned i = 0; i < g_compute_image_count; ++i)
            if (g_compute_images[i] == im) return;
        // Preserve the previous bytes even for write-only bindings: the
        // dispatch may cover only part of the image. The existing flush
        // runs after descriptor collection and before vkCmdDispatch.
        vk_tex_plain_alias_sample(im);
    }
    if (g_compute_image_count < sizeof g_compute_images / sizeof g_compute_images[0])
        g_compute_images[g_compute_image_count++] = im;
    else {
        g_compute_image_overflow = 1;
        vk_tex_plain_alias_storage_hazard(im);
    }
}
static void compute_images_written(void) {
    unsigned char complete[96] = {0};
    if (vk_tex_plain_alias_enabled() && !g_compute_image_overflow) {
        // Evaluate the previous baseline before advancing any writer in
        // this dispatch. No ordering is assumed between overlapping stores.
        for (unsigned i = 0; i < g_compute_image_count; ++i) {
            vkimg_t *im = g_compute_images[i];
            if (!vk_tex_plain_alias_compute_base(im)) continue;
            int conflict = 0;
            for (unsigned j = 0; j < g_compute_image_count; ++j) {
                if (i == j) continue;
                const vkimg_t *o = g_compute_images[j];
                if (!o || o->pool != im->pool) continue;
                if (o->off < 0 || o->size <= 0 ||
                    (o->off >= im->off ? (uint64_t)(o->off - im->off) < (uint64_t)im->size :
                                          (uint64_t)(im->off - o->off) < (uint64_t)o->size)) { conflict = 1; break; }
            }
            complete[i] = !conflict;
        }
    }
    int certified = 0;
    for (unsigned i = 0; i < g_compute_image_count; i++) {
        vkimg_t *im = g_compute_images[i];
        vk_tex_mark_written(im);
        if (complete[i]) { im->plain_alias_write = im->wseq; certified = 1; }
    }
    if (certified) ++g_guest_clear_revision;
    for (unsigned i = 0; i < g_compute_image_count; i++) vk_tex_bc_alias_publish(vk_cmd(), g_compute_images[i]);
}
// stage_set: integer views (uint/sint) and R32 storage format overrides.
// Each bit is an index in the shader binding table.
static uint64_t g_num_um, g_num_im, g_num_r32;
extern uint64_t g_tex_gen;
static void resolution_note_binding(int st, const dmsv_bind *b, vkimg_t *im, int storage) {
    uint32_t flags=storage ? NX_RO_STORAGE : NX_RO_SAMPLE;
    unsigned slot=0, usage=0;
    if (st==5) flags|=NX_RO_COMPUTE;
    if (st<0 || st>=6 || !S.sh[st] || !vk_shader_resolution_binding(S.sh[st],b->binding,&slot,&usage) ||
        slot==NX_RS_REF_UNKNOWN || (usage & (NX_RS_REF_UNSUPPORTED | NX_RS_REF_WRITES)) ||
        b->count!=1 || b->dim!=1 || (b->flags & 3)) flags|=NX_RO_UNKNOWN;
    vk_rs_note(im,flags);
}
// Collect physical source ratios at the actual descriptor resolution seam,
// including cache hits. Stage-local scale buffers use the translator binding
// metadata; never guess from a texture ID or a requested global percentage.
typedef struct { nx_rs_draw_samples samples; int failed; } rs_stage_collect;
static rs_stage_collect *g_rs_collect;
// Scoped to one fully certified direct physical fill or pointwise dispatch.
static int g_rs_compute_fill_active;
static void resolution_collect_sample(int st,const dmsv_bind *b,vkimg_t *im,int storage) {
    if (!im || !im->rs_backing) return;
    const vk_rs_variant *v=im->rs_backing;
    if (v->physical_w==im->w && v->physical_h==im->h) return;
    // A certified pointwise dispatch uses physical coordinates for both
    // storage writes and same-grid texelFetch; neither binding is remapped.
    if (st==5 && g_rs_compute_fill_active && nx_rs_storage_spv_format(im->nvn_format) &&
        v->image==im->img) return;
    nx_rs_raster r; unsigned slot,flags;
    int ok=((st>=0 && st<3) || st==5) && !storage && b->count==1 && b->dim==1 && !(b->flags&3) &&
        v->image==im->img && nx_rs_raster_init(&r,im->w,im->h,v->physical_w,v->physical_h) &&
        S.sh[st] && vk_shader_resolution_binding(S.sh[st],b->binding,&slot,&flags) &&
        slot!=NX_RS_REF_UNKNOWN && !(flags&(NX_RS_REF_UNSUPPORTED|NX_RS_REF_WRITES));
    if (!ok || !nx_rs_draw_sample(&g_rs_collect->samples,b->binding,r.scale,1)) g_rs_collect->failed=1;
}
static int guest_filter_source(int st, const dmsv_bind *binding, unsigned element, int storage) {
    return g_guest_filter_check && st == 1 && binding->binding == 1 && binding->count == 1 &&
        binding->desc == RD_SAMPLED && binding->dim == 1 && !(binding->flags & 3) && !element && !storage;
}

static void guest_check_source(const vkimg_t *im, VkImageView view) {
    const vkimg_t *dst = P_att[0].im;
    extern __thread VkFormat vk_view_fmt;
    extern __thread VkComponentMapping vk_view_swizzle;
    g_guest_source_ok = im && dst && view && im->img != dst->img &&
        spatial_guest_disjoint(im->pool,im->off,im->size,dst->pool,dst->off,dst->size) &&
        !im->novl && !im->plain_alias_incomplete && !im->rs_backing && im->wseq &&
        im->guest_clear_write == im->wseq && im->guest_clear_frame == g_tex_frame + 1 &&
        im->guest_clear_content && im->guest_clear_content == im->content_seq &&
        im->content_kind == VK_CONTENT_GPU &&
        im->guest_clear_submit > g_guest_rejected_submit &&
        im->fmt == VK_FORMAT_R8G8B8A8_UNORM && vk_view_fmt == im->fmt &&
        im->layout == VK_IMAGE_LAYOUT_GENERAL && im->levels == 1 && im->layers == 1 &&
        vk_view_range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && !vk_view_range.baseMipLevel &&
        vk_view_range.levelCount == 1 && !vk_view_range.baseArrayLayer && vk_view_range.layerCount == 1 &&
        im->w < P_att[0].w && im->h < P_att[0].h &&
        spatial_guest_enlargement(im->w, im->h, P_att[0].w, P_att[0].h);
    g_guest_sample_view=g_guest_source_ok?view:VK_NULL_HANDLE;
    if (!g_guest_source_ok || im->samples != 1 || !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return;
    const VkComponentMapping swz = vk_view_swizzle;
    if ((swz.r == VK_COMPONENT_SWIZZLE_IDENTITY || swz.r == VK_COMPONENT_SWIZZLE_R) &&
        (swz.g == VK_COMPONENT_SWIZZLE_IDENTITY || swz.g == VK_COMPONENT_SWIZZLE_G) &&
        (swz.b == VK_COMPONENT_SWIZZLE_IDENTITY || swz.b == VK_COMPONENT_SWIZZLE_B) &&
        (swz.a == VK_COMPONENT_SWIZZLE_IDENTITY || swz.a == VK_COMPONENT_SWIZZLE_A)) {
        g_guest_scene.image = im->img;
        g_guest_scene.extent = (VkExtent2D){im->w, im->h};
    }
}

static int tex_desc_for(int st, const dmsv_bind *b, uint64_t h, VkDescriptorImageInfo *ii, unsigned element, int storage) {   // the view's view_num
    int tid = vk_host_tid(h); const view_t *v = NULL; const tex_t *t = NULL;
    ii->imageLayout = VK_IMAGE_LAYOUT_GENERAL; ii->sampler = VK_NULL_HANDLE; ii->imageView = VK_NULL_HANDLE;
    int sc = storage ? img_fmt_cls(b->fmt) : 0;   // FINAL FANTASY TACTICS' UI composite declares its window image r32ui over an RGBA8 texture: the view is in the shader's class
    // A float storage binding and a sampled binding both have sc == 0.
    // Keep their cache classes separate so a sampled hit cannot bypass
    // marking the image as a GPU write destination.
    // Separate float texture arrays perform stricter target/type admission
    // than ordinary combined descriptors; never reuse an unchecked view.
    const int separate = !storage && b->kind==RK_TEXD;
    // Different declared formats of the same class must not share a view.
    int cache_class = storage ? 5+(int)b->fmt : separate ? 4 : 0;
    // Never share an RG8 descriptor with an ordinary R16 reader.
    if (!storage && !separate && (unsigned)b->binding<32 && (unsigned)st<6 && S.sh[st] &&
        (S.sh[st]->world_r16 & (1u<<b->binding))) cache_class=3;
    int trace_surface = g_pd_state == 1 && g_pd_full;
    int trace_alias = !storage && g_pd_state == 1 && (g_pd_effects || g_pd_full);
    unsigned ck = ((unsigned)tid * 2654435761u ^ (unsigned)b->dim * 97u ^ (unsigned)(b->flags & 3) ^ (unsigned)cache_class * 0x9E37u) % TVC;
    int logfs = g_x_logfs && S.sh[1] && S.sh[1]->key == g_x_logfs && st == 1; static int nlogfs; if (logfs && nlogfs >= 60) logfs = 0;
    int guest = guest_filter_source(st, b, element, storage);
    if (tid && g_var_now != 3 && !g_tracing && !logfs && !trace_alias && !trace_surface && !guest && g_tvc[ck].epoch == g_set_epoch && g_tvc[ck].gen == g_tex_gen && g_tvc[ck].tid == tid && g_tvc[ck].dim == b->dim && g_tvc[ck].arr == (b->flags & 1) && g_tvc[ck].ms == (b->flags & 2) && g_tvc[ck].sc == cache_class) {
        ii->imageView = g_tvc[ck].v; if (g_tvc[ck].im) g_tvc[ck].im->last_use = mtl_last_fence() + 1; vk_texdump_note(g_tvc[ck].im);
        if (storage) note_storage_image(st, g_tvc[ck].im);
        else {
            vk_tex_plain_alias_sample(g_tvc[ck].im);
            vk_tex_bc_alias_sample(g_tvc[ck].im);
        }
        // Cached views still participate in the per-draw attachment-order proof.
        vk_watch(g_tvc[ck].im, "sampled or image");
        if (!storage) plain_alias_pending_sample(g_tvc[ck].im);
        if (vk_rs_tracking()) resolution_note_binding(st,b,g_tvc[ck].im,storage);
        if (g_rs_collect) resolution_collect_sample(st,b,g_tvc[ck].im,storage);
        if (!storage && !separate) ii->sampler = samp_for(st, b, h, g_tvc[ck].num != 0, element);
        return g_tvc[ck].num;
    }
    int num = 0;
    vkimg_t *im = NULL;
    int found = tid && g_var_now != 3 && vk_tex_by_id(tid, &v, &t) && t;
    if (found && separate) {
        // Resolve the exact registration once. The old array loop looked
        // it up before calling this routine, even on a view-cache hit.
        int target = v && v->set_target ? v->target : t->d.target;
        int fits = b->dim == 3 ? (t->d.width == t->d.height && (target == 8 || target == 9 || (target == 4 && t->d.depth >= 6))) :
                   b->dim == 2 ? target == 2 : b->dim == 1 ? (target == 1 || target == 4 || target == 8 || target == 9) : (target == 0 || target == 3);
        if (!fits || view_num(t,v)) { found=0; t=NULL; v=NULL; }
    }
    if (found) {
        // a storage image the shader declares as integers over a float or unorm texture of the same texel size: a view of the same image in that class, so the shader
        // reads the texels' bits (FINAL FANTASY TACTICS' UI composite loads its RGBA8 window as r32ui; through a float view its blend came out yellow and white).
        // Native integer textures need the same exact declared storage-format
        // check: their component layout can differ despite equal texel size.
        extern __thread VkFormat vk_view_fmt;
        VkFormat vf = 0; const vkfmt_t *tf = sc ? vk_fmt(v && v->set_format ? v->format : t->d.format) : NULL;
        if (tf && !tf->compressed && !tf->dec && !tf->depth && !tf->stencil)
            vf=vk_storage_int_fmt(tf->bpb,b->fmt);
        // Do not bind a differently typed backing when integer
        // reinterpretation is required but unavailable.
        // A view cannot change the image's sample count. Reject incompatible
        // shader bindings before allocation, then confirm the resolved backing.
        if ((!sc || vf) && (t->d.samples > 1) == !!(b->flags & 2)) {
            if (cache_class==3 && t->d.format==NVN_FORMAT_R16 && t->d.width==t->d.height &&
                (((t->d.width==96 || t->d.width==192) && t->d.target==1) ||
                 (t->d.width==448 && t->d.target==4 && t->d.depth==3) ||
                 (t->d.width==1024 && t->d.target==4 && t->d.depth==8)))
                ii->imageView=vk_tex_view(t,v,b->dim,b->flags&1,VK_VIEW_WORLD_R16,&im);
            if (!ii->imageView)
                ii->imageView = storage ? vk_tex_storage_view(t,v,b->dim,b->flags&1,&im,vf) : vk_tex_view(t,v,b->dim,b->flags&1,0,&im);
        }
        if (ii->imageView && ((vf && vk_view_fmt!=vf) ||
            (im && (im->samples > 1) != !!(b->flags & 2)))) {ii->imageView=VK_NULL_HANDLE;im=NULL;}
        if (storage && ii->imageView) note_storage_image(st,im);
        if (!storage && ii->imageView) plain_alias_pending_sample(im);
        if (trace_alias && ii->imageView && im && S.sh[st]) {
            vkimg_t producer;
            uint64_t key = S.sh[st]->key;
            if (vk_tex_trace_alias(im, key, st, b->binding, g_set_epoch, g_sub_pass - 1, g_pd_capture_id,
                                   trace_surface ? &producer : NULL) && trace_surface) {
                VKLOG("[alias-registration] serial %llu %ux%u mips %u texture flags %#x pool flags %#x, layout %u packaged data %u",
                      (unsigned long long)t->serial, t->d.width, t->d.height, t->d.levels, t->d.flags,
                      t->pool ? t->pool->flags : 0u, t->has_layout, t->has_pkg_data);
                surface_alias_add("alias-consumer", im, ii->imageView, vk_view_fmt,
                                  vk_view_range, st, b->binding, key);
                VkImageAspectFlags aspect = producer.aspect & (~producer.aspect + 1);
                VkImageSubresourceRange range = {aspect, 0, 1, 0, 1};
                surface_alias_add("alias-producer", &producer, VK_NULL_HANDLE, producer.fmt,
                                  range, st, b->binding, key);
            }
        }
        if (vf && ii->imageView && vk_view_fmt == vf) { static int once; if (!once++) VKLOG("storage image: nvn format %#x viewed as vk %d for a %s image binding", t->d.format, vf, sc == 1 ? "uint" : "int"); }
        // DM_VK_BIND_DUMP=<pixel shader key hex>:<binding>: write the storage of the texture that binding really resolved to (slots alone are polluted by stale
        // entries from earlier draws and say nothing about which binding reads which); deswizzle it offline with the dimensions in the line
        { static int bd_read; static const char *bd; if (!bd_read) { bd = getenv("DM_VK_BIND_DUMP"); bd_read = 1; }   // read once: this runs for every texture binding of every game
          if (bd && S.sh[1] && t->mem && t->L.size) {
              char want[64]; snprintf(want, sizeof want, "%016llx:%d", (unsigned long long)S.sh[1]->key, (int)b->binding);
              size_t wl = strlen(want);
              if (!strncmp(bd, want, wl) && (bd[wl] == 0 || bd[wl] == ':' || bd[wl] == ',')) {
                  static char done[8][64]; static int nd; int seen = 0;
                  for (int i = 0; i < nd; i++) if (!strcmp(done[i], want)) seen = 1;
                  const char *root = getenv("DM_ROOT"); char path[1024];
                  if (!seen && nd < 8) {
                      snprintf(path, sizeof path, "%s/bind_%016llx_b%d_%ux%u_f%x_s%llu.bin", root ? root : ".", (unsigned long long)S.sh[1]->key, (int)b->binding,
                               t->d.width, t->d.height, t->d.format, (unsigned long long)t->serial);
                      FILE *f = fopen(path, "wb");
                      if (f) { fwrite(t->mem, 1, t->L.size, f); fclose(f); snprintf(done[nd++], sizeof done[0], "%s", want);
                               VKLOG("bind dump: %s: %ux%u nvn format %#x levels %u, %llu bytes", path, t->d.width, t->d.height, t->d.format, t->d.levels, (unsigned long long)t->L.size); }
                  }
              }
          } }
        if (logfs) nlogfs++;
        if (g_tracing || logfs) VKLOG("  %stexture binding %d handle %#llx id %d: %ux%u nvn format %#x target %d serial %llu pool %p+%#llx size %#llx (mem %p, flags %#x, pool flags %#x, packaged layout %d) → image %p (%ux%u fmt %d layers %u levels %u, gpu-written %d) view %p", logfs ? "logfs " : "", b->binding, (unsigned long long)h, tid, t->d.width, t->d.height, t->d.format, t->d.target,
                             (unsigned long long)t->serial, (const void *)t->pool, (unsigned long long)t->off, (unsigned long long)t->L.size, (const void *)t->mem, (unsigned)t->d.flags, t->pool ? (unsigned)t->pool->flags : 0u, (int)t->has_layout, (void *)im, im ? im->w : 0, im ? im->h : 0, im ? im->fmt : 0, im ? im->layers : 0, im ? im->levels : 0, im ? (int)im->gpu_w : -1, (void *)ii->imageView);
        if (im) im->last_use = mtl_last_fence() + 1;
        if (vk_rs_tracking()) resolution_note_binding(st,b,im,storage);
        if (g_rs_collect) resolution_collect_sample(st,b,im,storage);
        if (ii->imageView) num = view_num(t, v);
        if (ii->imageView) { g_tvc[ck].epoch = g_set_epoch; g_tvc[ck].gen = g_tex_gen; g_tvc[ck].tid = tid; g_tvc[ck].dim = b->dim; g_tvc[ck].arr = b->flags & 1; g_tvc[ck].ms = b->flags & 2; g_tvc[ck].v = ii->imageView; g_tvc[ck].im = im; g_tvc[ck].num = num; g_tvc[ck].sc = cache_class; }
    }
    if (trace_surface) {
        extern __thread VkComponentMapping vk_view_swizzle;
        surface_descriptor(im, ii->imageView, st, b->binding, element, storage, vk_view_swizzle);
    }
    if (guest) guest_check_source(im, ii->imageView);
    if (!ii->imageView) {
        if (g_tracing) VKLOG("  texture binding %d handle %#llx id %d: no texture (%s) → a dummy view", b->binding, (unsigned long long)h, tid, !tid ? "ID 0" : g_var_now == 3 ? "variant 3" : !t ? "the ID is not registered" : "no view");
        // Preserve the actual requested view class, including signed
        // integer and stencil sampling, even when the real view is refused.
        num = t ? view_num(t,v) : 0;
        if (storage && sc) {
            ii->imageView=vk_dummy_storage_view(b->dim==0xff?1:b->dim,b->flags&1,(b->flags&2)!=0,b->fmt);
            num=0;
            static unsigned reports;
            if (reports<16) {++reports;VKLOG("[RED] integer storage binding %u format %u: %s",b->binding,b->fmt,ii->imageView?"exact-format dummy":"unavailable");}
        } else ii->imageView = vk_dummy_view(b->dim == 0xff ? 1 : b->dim, b->flags & 1, (b->flags & 2) != 0, storage, num);
    }
    if (!storage && !separate) ii->sampler = samp_for(st, b, h, num != 0, element);
    return num;
}
// Reuse within a submission (the cache is emptied when it begins, vk_exec_reset): descriptor sets by their whole content (layout, and every buffer range,
// view, sampler and texel buffer view written), and driver segments by their bytes. Unity draws many times with the same bindings, and every new set
// is an allocation and a vkUpdateDescriptorSets; the driver segment's copy is shared so that a set using it can match.
enum { SETC = 8192, DRVC = 1024 };
static vk_set_cache_entry g_setc[SETC];
// A hash collision must not reuse different descriptors (#2). Keys own explicit Vulkan fields, never scratch pointers or C padding.
// The CPU arena is bounded at 16 MiB and reused at the next submission. When full, new sets simply stay uncached.
enum { SET_KEY_WORDS = 2048, SET_KEY_ARENA_WORDS = 2 * 1024 * 1024 };
static uint64_t g_set_keys[SET_KEY_ARENA_WORDS], g_set_key_epoch;
static size_t g_set_key_used;
// Keep equality bytes in ordinary CPU memory: mapped scratch may be uncached.
// The maximum live prefix is c2's 0x968 bytes; bytes beyond each prefix are zero.
// GPU-written segments must stay outside this immutable cache.
static struct { uint64_t h, epoch; VkBuffer b; VkDeviceSize o; size_t n; uint8_t data[0x968]; } g_drvc[DRVC];
static uint64_t g_bind_gen[6];
// C2 contains only replay-owned handle bindings, not pointed-to guest data.
// Graphics C0 contains immutable SSBO addresses/ranges and base instance.
// Both are scoped to submission scratch. Direct compute C0 uses an exact
// state snapshot; indirect compute retains its separate GPU-written segment.
static struct { uint64_t epoch, bind; VkBuffer b; VkDeviceSize o; uint32_t binst; } g_drv_memo[6][3];
uint64_t g_set_key_bypass;   // cacheable misses left uncached because their bucket or the per-submission key arena is full
uint64_t g_set_hits, g_set_new, g_ns_set_build, g_ns_set_hash, g_ns_set_new;   // descriptor sets: reused, new; time collecting their descriptors, hashing them, allocating and writing new ones
// content hash of descriptor sets and driver segments: 8 bytes a step (a set with 32-slot texture arrays is several KB, which byte-wise FNV took milliseconds a frame over)
static inline uint64_t fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, b + i, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}
// Static descriptor content only: stage_set has already moved dynamic buffer offsets to the bind.
// 2048 words cover its 96 writes, 384 image entries and 96 buffer/texel entries; larger keys bypass caching.
static inline void set_key_word(uint64_t *key, size_t *count, uint64_t *hash, uint64_t value) {
    key[(*count)++] = value;
    *hash = (*hash ^ value) * UINT64_C(0x9E3779B97F4A7C15);
    *hash ^= *hash >> 29;
}

static size_t set_key(uint64_t key[SET_KEY_WORDS], VkDescriptorSetLayout layout,
                      const VkWriteDescriptorSet *w, uint32_t nw, uint64_t *hash) {
    size_t n = 0;
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    set_key_word(key, &n, &h, (uint64_t)layout);
    set_key_word(key, &n, &h, nw);
    for (uint32_t i = 0; i < nw; i++) {
        const VkWriteDescriptorSet *x = &w[i];
        unsigned kind = x->pBufferInfo ? 1 : x->pImageInfo ? 2 : x->pTexelBufferView ? 3 : 0;
        size_t stride = kind == 3 ? 1 : 3;
        if (!kind || SET_KEY_WORDS - n < 5 || x->descriptorCount > (SET_KEY_WORDS - n - 5) / stride) {
            *hash = UINT64_C(0xcbf29ce484222325);
            return 0;
        }
        set_key_word(key, &n, &h, x->dstBinding);
        set_key_word(key, &n, &h, x->dstArrayElement);
        set_key_word(key, &n, &h, (uint64_t)x->descriptorType);
        set_key_word(key, &n, &h, x->descriptorCount);
        set_key_word(key, &n, &h, kind);
        if (kind == 1) {
            for (uint32_t j = 0; j < x->descriptorCount; j++) {
                const VkDescriptorBufferInfo *b = &x->pBufferInfo[j];
                set_key_word(key, &n, &h, (uint64_t)b->buffer);
                set_key_word(key, &n, &h, b->offset);
                set_key_word(key, &n, &h, b->range);
            }
        } else if (kind == 2) {
            for (uint32_t j = 0; j < x->descriptorCount; j++) {
                const VkDescriptorImageInfo *im = &x->pImageInfo[j];
                set_key_word(key, &n, &h, (uint64_t)im->sampler);
                set_key_word(key, &n, &h, (uint64_t)im->imageView);
                set_key_word(key, &n, &h, (uint64_t)im->imageLayout);
            }
        } else {
            for (uint32_t j = 0; j < x->descriptorCount; j++)
                set_key_word(key, &n, &h, (uint64_t)x->pTexelBufferView[j]);
        }
    }
    *hash = h;
    return n;
}
static void drv_shared(int st, int bank, VkBuffer *buf, VkDeviceSize *off, int dyn) {   // the driver segment: built, then one copy per distinct content in the submission
    typeof(g_drv_memo[0][0]) *m = (bank || (st >= 0 && st < 3)) && !g_x_nodrvc && !g_x_setverify ? &g_drv_memo[st][bank ? 1 + !!dyn : 0] : NULL;
    uint32_t binst = bank ? 0 : g_draw_binst;
    if (m && m->epoch == g_set_epoch && m->bind == g_bind_gen[st] && m->binst == binst && m->b) {
        *buf = m->b; *off = m->o; return;
    }
    // Direct compute C0 depends on the actual group counts and buffer
    // bindings, not the guest bytes stored in those buffers. Compare exact
    // replay-owned snapshots; indirect C0 bypasses drv_shared in stage_set.
    static struct { uint64_t epoch; uint32_t groups[3];
        typeof(S.ubo[5]) ubo; typeof(S.ssbo[5]) ssbo;
        VkBuffer b; VkDeviceSize o; } cm;
    int compute = st == 5 && bank == 0 && !g_x_nodrvc && !g_x_setverify;
    if (compute && cm.b && cm.epoch == g_set_epoch &&
        !memcmp(cm.groups, g_dispatch, sizeof cm.groups) &&
        !memcmp(cm.ubo, S.ubo[5], sizeof cm.ubo) &&
        !memcmp(cm.ssbo, S.ssbo[5], sizeof cm.ssbo)) {
        *buf = cm.b; *off = cm.o; return;
    }
    uint8_t d[0x1000]; drv_segment(st, bank, d, dyn);
    // only the bytes drv_segment can write are hashed (bank 0 ends at 0x648, the c2 table at 0x968; the rest is always zero): 4 KB was 512 hash steps a segment
    size_t n = bank ? 0x968 : 0x648;
    uint64_t h = fnv(0xcbf29ce484222325ull, d, n); unsigned k = (unsigned)(h % DRVC);
    // If different banks hash alike, include the longer live prefix so its tail
    // cannot be mistaken for the shorter bank's implicit zeros.
    size_t compare = n > g_drvc[k].n ? n : g_drvc[k].n;
    if (g_drvc[k].epoch == g_set_epoch && g_drvc[k].h == h && !g_x_nodrvc && !memcmp(g_drvc[k].data, d, compare)) { *buf = g_drvc[k].b; *off = g_drvc[k].o; }
    else {
        uint8_t *p = vk_scratch(0x1000, V.props.limits.minUniformBufferOffsetAlignment, buf, off); memcpy(p, d, sizeof d);
        g_drvc[k].h = h; g_drvc[k].epoch = g_set_epoch; g_drvc[k].b = *buf; g_drvc[k].o = *off; g_drvc[k].n = n;
        memcpy(g_drvc[k].data, d, n); memset(g_drvc[k].data + n, 0, sizeof g_drvc[k].data - n);
    }
    if (m) *m = (typeof(*m)){g_set_epoch, g_bind_gen[st], *buf, *off, binst};
    if (compute) {
        cm.epoch = g_set_epoch; cm.b = *buf; cm.o = *off;
        memcpy(cm.groups, g_dispatch, sizeof cm.groups);
        memcpy(cm.ubo, S.ubo[5], sizeof cm.ubo);
        memcpy(cm.ssbo, S.ssbo[5], sizeof cm.ssbo);
    }
}
// A binding that runs past its chunk's end into the pool's next chunk (pools over ZC_CHUNK come in chunks, each its own buffer, and the replay looks a binding up by its first byte):
// the GPU would read past the buffer, and with robustBufferAccess off it saw zeros. Found with smaller chunks in a fork: Pokemon Pokopia's per-frame constants, a 64 MB ring, crossed
// a 16 MB chunk's end about 2.5 times a second on an AYN Thor, one frame of black objects with a white bloom halo or a model's bones collapsed each time a draw read past it (7 in 3
// minutes at one spot, 0 with this). A constant buffer is bound from a copy of the whole range out of CPU memory (vk_ubd_read, as a deferred update's shadow); a storage or index
// range is memory the GPU may write, so it is counted and named, not copied
extern uint64_t g_ubd_gen;
static uint64_t g_cross[4];   // ranges across a chunk's end: constant buffers copied, storage buffers, vertex buffers (their bound range), index buffers (the draw's indices)
static void vk_cross(int k, uint64_t a, uint64_t n, const vkpool_t *p) {
    // vertex buffers: the stream's bound range, which a draw may read only part of (Pokopia, 16 MB chunks: 32,768 such bindings in 3 minutes of ~1 MB ranges, no wrong frame)
    static const char *const what[4] = {"constant buffer ranges (bound from a copy)", "storage buffer ranges", "vertex buffer bound ranges (a draw may read less)", "index ranges"};
    uint64_t c = ++g_cross[k]; if (!(c & (c - 1))) VKLOG("%s%llu %s across a memory pool chunk's end (this one %#llx +%#llx, the chunk ends at %#llx)", k == 1 || k == 3 ? "[RED] " : "", (unsigned long long)c, what[k],
                                                           (unsigned long long)a, (unsigned long long)n, (unsigned long long)p->hi);
}
// A vertex or index binding needs the same pool for the Vulkan offset and
// the cross-chunk diagnostic. Resolve it once per binding.
static VkBuffer primitive_buffer(uint64_t address, uint64_t size, VkDeviceSize *offset, int kind) {
    vkpool_t *pool = vk_pool_of(address, 1);
    if (!pool) return VK_NULL_HANDLE;
    if (size > pool->hi - address && pool->hi < pool->end)
        vk_cross(kind, address, size, pool);
    *offset = address - pool->lo + pool->boff;
    return pool->buf;
}
// a constant buffer binding's descriptor (stage_set, set_memo_get): its pool's buffer from the alignment boundary below it, or the shadow of the deferred updates over it
static int cbuf_desc(int st, const vkshader_t *s, const dmsv_bind *b, VkDescriptorBufferInfo *bi) {
    const p_bind_buf *u = b->reg >= 0 && b->reg < 16 ? &S.ubo[st][b->reg] : NULL;
    uint64_t n = u && u->size ? (u->size > 65536 ? 65536 : u->size) : 65536; VkBuffer buf; VkDeviceSize off;
    vkpool_t *p = g_var_now != 9 && u && u->addr ? vk_pool_of(u->addr, 1) : NULL;
    if (!p) { *bi = (VkDescriptorBufferInfo){vk_zero_buffer(), 0, 65536}; return 0; }
    buf = p->buf; off = u->addr - p->lo;
    if (n > p->hi - u->addr) {
        if (p->hi < p->end && n <= p->end - u->addr) {   // cross-chunk CPU snapshot; valid only for the current pool mapping
            static struct { uint64_t a, n, ep, gen; uint32_t pool; VkBuffer b; VkDeviceSize o; } cc[16]; unsigned k = (unsigned)(u->addr >> 8) % 16;
            uint32_t pool=vk_pool_gen();
            if (cc[k].a != u->addr || cc[k].n != n || cc[k].ep != g_set_epoch || cc[k].gen != g_ubd_gen || cc[k].pool != pool) {
                uint8_t *d = vk_scratch(n, V.props.limits.minUniformBufferOffsetAlignment, &buf, &off); vk_ubd_read(u->addr, n, d); vk_cross(0, u->addr, n, p);
                cc[k].a = u->addr; cc[k].n = n; cc[k].ep = g_set_epoch; cc[k].gen = g_ubd_gen; cc[k].pool=pool; cc[k].b = buf; cc[k].o = off;
            } else { buf = cc[k].b; off = cc[k].o; }
            ubo_log(s, st, b->reg, u->addr, n); *bi = (VkDescriptorBufferInfo){buf, off, n}; return 1;
        }
        n = p->hi - p->lo - off;
    }
    ubo_log(s, st, b->reg, u->addr, n);
    // Only shrink deferred copies. Unchanged pool descriptors, cross-chunk
    // snapshots and submit-time reads keep their guest range and identity.
    uint64_t copy=n;
    if ((unsigned)st<2 && n>4096 && s->b && b>=s->b && b-s->b<96 &&
        !(off & (V.props.limits.minUniformBufferOffsetAlignment-1))) {
        unsigned end=s->cbuf_extent[b-s->b];
        if (end && end<n) copy=end;
    }
    if (vk_ubd_shadow(u->addr, copy, &buf, &off)) { *bi = (VkDescriptorBufferInfo){buf, off, copy}; return 1; }   // deferred updates in it: their shadow
#ifdef __ANDROID__
    int vk_su_bind(uint64_t,uint64_t,uint64_t,VkBuffer *,VkDeviceSize *);
    if ((unsigned)st<2 && n==u->size && vk_su_bind(u->addr,n,g_set_epoch,&buf,&off)) {
        *bi=(VkDescriptorBufferInfo){buf,off,n}; return 1;
    }
#endif
    VkDeviceSize al = V.props.limits.minUniformBufferOffsetAlignment; if (off % al) VKRED_ONCE(40, "uniform buffer at an offset not aligned to %llu", (unsigned long long)al);
    *bi = (VkDescriptorBufferInfo){buf, p->boff + off - off % al, n + off % al};   // (off is from the pool's start, its buffer starts boff before it)
    return 2; // original pool binding, not a materialized shadow
}
// The set a stage's last draw got, and what it was built from. Between two draws most stages change no texture, sampler, image or storage buffer, only
// the offsets of their constant buffers, which go to the bind (dynamic uniform buffers). Then nothing is collected or hashed: the constant buffers alone are
// looked at again, and their buffer and range must be the same (the offset too for one that is not dynamic). It holds within one submission (the sets and
// the driver segments' copies are its own) while the stage's shader and bindings (g_bind_gen, g_ubo_gen; only real changes count), the texture IDs (g_tex_gen),
// sampler IDs (g_samp_gen), memory pools (vk_pool_gen) and the base instance (the driver segment's c0 + 0x644) are unchanged. Images keep the last_use the
// first build gave them: the fence it names is the same for the whole submission. Not for compute (its driver segment holds the dispatch size and its storage
// buffers are marked written), nor for a shader that reads handles or addresses from uniform buffer memory (that memory changes under the same bindings).
// DM_VK_X_NOSETMEMO=1 (live): always collected. DM_VK_X_SETVERIFY=1 (live): one hit in 64 is collected anyway and compared, [RED] on a difference
enum { MEMO_CB = VK_DESC_MEMO_CB };
typedef struct { vkshader_t *s; uint64_t epoch, bind, ubo, ubd, tex, samp, h, um, im, clear_revision; uint32_t pool, binst, dofs[96]; int ncb; float scene_scale; uint8_t ci[MEMO_CB], cpos[MEMO_CB], direct[MEMO_CB]; VkDescriptorBufferInfo cd[MEMO_CB]; uint64_t crev[MEMO_CB]; VkDescriptorSet set; } set_memo_t;
static set_memo_t g_smemo[3]; static uint64_t g_ubo_reg_gen[6][16];
static uint64_t g_ubo_gen[6];   // a stage's handles or storage buffers changed (bind_handles_rec, OP_BIND_SSBO), its uniform buffers (OP_BIND_UBO)
uint64_t g_set_memo, g_set_memo_bad;   // memo hits, and differences the verify mode found
extern uint64_t g_ubd_gen; uint32_t vk_pool_gen(void);
static int set_memo_ok(vkshader_t *s) {
    if(!s->setmemo)s->setmemo=(vk_descriptor_traits_get(&s->desc_traits,s->b,s->nbind)&VK_DESC_MEMO)?1:2;
    return s->setmemo == 1;
}
int vk_ubd_range_unchanged(uint64_t prior,uint64_t a,uint64_t n);
static int set_memo_get(int st, vkshader_t *s, uint32_t *dofs) {
    set_memo_t *m = &g_smemo[st];
    // Revisit image bindings after new alias producer evidence, including
    // integer transfers feeding compressed views. Buffer-only memos retain
    // their existing lifetime when plain-alias certification is disabled.
    if (m->clear_revision && m->clear_revision != g_guest_clear_revision) return 0;
    // Private targets never replace sampled views. Only the fragment
    // support buffer differs from native descriptor bindings.
    if (st==1 && m->scene_scale!=(rs_scene_active && g_rs_pass_scaled?g_rs_raster.scale:1.0f)) return 0;
    if (m->s != s || m->epoch != g_set_epoch || m->bind != g_bind_gen[st] || m->tex != g_tex_gen || m->samp != __atomic_load_n(&g_samp_gen, __ATOMIC_ACQUIRE) || m->pool != vk_pool_gen() || m->binst != g_draw_binst) return 0;
    if (m->ubo != g_ubo_gen[st] || m->ubd != g_ubd_gen) {   // the constant buffers again: most draws move only their offsets
        // Publish direct-binding certificates only if every descriptor
        // still matches. A failed memo probe must not change its old proof.
        uint8_t direct[MEMO_CB]; memcpy(direct,m->direct,(size_t)m->ncb);
        uint32_t offsets[96];
        memcpy(offsets,m->dofs,sizeof *offsets*(size_t)s->ndyn);
        for (int c = 0; c < m->ncb; c++) {
            const dmsv_bind *b = &s->b[m->ci[c]];
            unsigned reg = (unsigned)b->reg;
            if (reg < 16 && m->crev[c] == g_ubo_reg_gen[st][reg]) {
                if (m->ubd == g_ubd_gen) continue;
                const p_bind_buf *u=&S.ubo[st][reg];
                uint64_t n=u->size ? (u->size>65536?65536:u->size) : 65536;
                if (direct[c] && vk_ubd_range_unchanged(m->ubd,u->addr,n)) continue;
            }
            VkDescriptorBufferInfo d; int bound=cbuf_desc(st, s, b, &d);
            direct[c]=bound==2;
            if (d.buffer != m->cd[c].buffer || d.range != m->cd[c].range || (m->cpos[c] == 0xff && d.offset != m->cd[c].offset)) return 0;
            if (m->cpos[c] != 0xff) offsets[m->cpos[c]] = (uint32_t)d.offset; }
        for (int c = 0; c < m->ncb; c++) {
            unsigned reg = (unsigned)s->b[m->ci[c]].reg;
            m->crev[c] = reg < 16 ? g_ubo_reg_gen[st][reg] : 0;
        }
        memcpy(m->dofs,offsets,sizeof *offsets*(size_t)s->ndyn);
        memcpy(m->direct,direct,(size_t)m->ncb);
        m->ubo = g_ubo_gen[st]; m->ubd = g_ubd_gen; }
    memcpy(dofs, m->dofs, sizeof *dofs * (size_t)s->ndyn); g_num_um = m->um; g_num_im = m->im; g_num_r32 = 0;
    return 1;
}
// Overflow invalidates the entire descriptor set. Callers already skip
// the draw/dispatch when a stage cannot supply a set.
static _Atomic uint64_t g_descriptor_capacity_skips;
uint64_t vk_descriptor_capacity_skips(void) {
    return atomic_load_explicit(&g_descriptor_capacity_skips, memory_order_relaxed);
}

// dofs (at least s->ndyn entries): the dynamic offsets of the set's dynamic uniform buffers, in binding order as vkCmdBindDescriptorSets takes them
// indirect_c0 (compute only): a fresh segment for this dispatch's GPU-written counts; never put mutable bytes in drv_shared's content cache.
static VkDescriptorSet stage_set(int st, vkshader_t *s, uint32_t *dofs, VkDescriptorBufferInfo *indirect_c0) {
    // The shader's fixed-size dynamic-offset table bounds valid reflection.
    if (s->nbind < 0 || s->nbind > (int)sizeof s->dyn ||
        s->ndyn < 0 || s->ndyn > (int)sizeof s->dyn)
        goto capacity_exceeded;
    unsigned traits=vk_descriptor_traits_get(&s->desc_traits,s->b,s->nbind);
    // Check before descriptor memo hits: storage/unknown descriptors can write beyond tracked transfer ranges.
    if(vk_readback_ranges()&&(traits&VK_DESC_WRITE_UNKNOWN))vk_readback_unknown();
    int memo = vk_desc_alias_memo_allowed(traits,S.pass_open,P_plain_alias_active,P_color_cleared|P_color_drawn) && !g_guest_filter_check && (!rs_scene_active || g_rs_pass_scaled) && !(g_rs_replay && vk_rs_cache_has_scaled()) && !vk_rs_tracking() && st < 3 && !g_texel_snapshots[st].have_snapshot && !(g_pd_state == 1 && (g_pd_effects || g_pd_full)) && !g_x_nosetmemo && !g_tracing && !g_var_now && !g_x_nosetc && !g_x_nodrvc && !g_ubolog_key && g_td_off < 0 && set_memo_ok(s), verify = 0;
    uint32_t vd[96]; uint64_t vum = 0, vim = 0;   // verify: what the memo gave
    if (memo && set_memo_get(st, s, dofs)) { static unsigned nv; if (!g_x_setverify || ++nv % 64) { g_set_memo++; return g_smemo[st].set; }
        verify = 1; memcpy(vd, dofs, sizeof *dofs * (size_t)s->ndyn); vum = g_num_um; vim = g_num_im; }
    uint64_t initial_clear_revision = g_guest_clear_revision;
    uint64_t clear_revision = vk_tex_plain_alias_enabled() ? initial_clear_revision : 0;
    uint64_t gtex = g_tex_gen, gsamp = __atomic_load_n(&g_samp_gen, __ATOMIC_ACQUIRE); uint32_t gpool = vk_pool_gen();   // before collecting: a change racing it (game thread) leaves the memo outdated
    VkDescriptorSet set = VK_NULL_HANDLE; struct { uint32_t b, o; int i; } dp[96]; int nd = 0;
    const int diag_timing = g_prof_on || vk_pass_dump_user_active();
    uint64_t tb0 = diag_timing ? tick() : 0;
    VkWriteDescriptorSet w[96]; VkDescriptorBufferInfo bi[96]; VkDescriptorImageInfo ii[96 * 4]; VkBufferView bv[128]; uint32_t nw = 0, nii = 0, nbv = 0;
    rs_stage_collect rs; int rs_support=-1;
    if (g_rs_replay && vk_rs_cache_has_scaled()) { memset(&rs,0,sizeof rs); g_rs_collect=&rs; }
    int ncb = 0; uint8_t mci[MEMO_CB], mdirect[MEMO_CB]; VkDescriptorBufferInfo mcd[MEMO_CB];   // the constant buffers, for the memo
    g_num_um = g_num_im = g_num_r32 = 0;
    int dynslots=DM_GAME_TEX_DYN_SLOTS&&(traits&VK_DESC_DYNAMIC);
    for (int i = 0; i < s->nbind; i++) {
        if (nw >= sizeof w / sizeof *w) goto capacity_exceeded;
        const dmsv_bind *b = &s->b[i];
        if (memo && (b->kind==RK_IMG || b->kind==RK_TEX || b->kind==RK_TEX_C2A ||
                     b->kind==RK_TEXD || b->kind==RK_TEX_UBO || b->kind==RK_IMG_UBO))
            clear_revision = initial_clear_revision;
        VkWriteDescriptorSet *wr = &w[nw]; memset(wr, 0, sizeof *wr);
        wr->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wr->dstSet = set; wr->dstBinding = b->binding; wr->descriptorCount = 1;
        VkBuffer buf; VkDeviceSize off, len;
        switch (b->kind) {
        case RK_SUPPORT:
            if (rs_scene_active && g_rs_pass_scaled && st==1) {
                // Every sample remains native. All fragment stages at the
                // same raster scale can share slot zero until scratch retires.
                static uint64_t support_epoch;
                static float support_scale;
                static VkDescriptorBufferInfo support;
                if (support_epoch!=g_set_epoch || support_scale!=g_rs_raster.scale) {
                    if (!vk_shader_resolution_support(s,g_rs_raster.scale,NULL,0,&support)) return VK_NULL_HANDLE;
                    support_epoch=g_set_epoch;
                    support_scale=g_rs_raster.scale;
                }
                bi[nw]=support;
            } else bi[nw]=(VkDescriptorBufferInfo){vk_support_buffer(),0,65536};
            if (g_rs_collect) rs_support=(int)nw;
            break;
        case RK_C1:
            vk_shader_c1(s, &buf, &off, &len);
            bi[nw] = (VkDescriptorBufferInfo){buf, off, len};
            if (st < 3 && g_input_collect_descriptors && s->c1_len)
                input_capture_descriptor("graphics-c1", st, b->binding, 0, bi[nw], NULL);
            break;
        case RK_CBUF: {
            int bound = cbuf_desc(st, s, b, &bi[nw]);
            if (g_guest_filter_check && st == 1 && b->binding == 2)
                g_guest_uniform_ok = bound && bi[nw].range >= 8 * sizeof(float);
            if (bound && st == 5 && g_sc.usage)
                surface_uniform_queue(s->key, b->binding, b->reg, bi[nw]);
            if (bound && st < 3 && g_input_collect_descriptors)
                input_capture_descriptor("graphics-ubo", st, b->binding, 0, bi[nw], NULL);
            if (ncb < MEMO_CB) { mci[ncb] = (uint8_t)i; mdirect[ncb]=bound==2; mcd[ncb++] = bi[nw]; }
            break;
        }
        case RK_DRV: {
            if (indirect_c0 && st == 5 && b->reg == 0) {
                if (!indirect_c0->buffer) {   // several bindings of c0 in one shader share this dispatch's segment
                    uint8_t *d = vk_scratch(0x1000, V.props.limits.minUniformBufferOffsetAlignment, &indirect_c0->buffer, &indirect_c0->offset);
                    drv_segment(st, 0, d, dynslots); indirect_c0->range = 0x1000;
                }
                bi[nw] = *indirect_c0;   // retain the real offset before dynamic descriptors move it into dofs
            } else { VkBuffer sb; VkDeviceSize so; drv_shared(st, b->reg, &sb, &so, dynslots); bi[nw] = (VkDescriptorBufferInfo){sb, so, 0x1000}; }
            break; }
        case RK_SBUF: case RK_UBO_PTR: case RK_SBUF_UBO: {
            uint64_t a = 0, n = 0;
            if (b->kind == RK_SBUF && b->reg >= 0 && b->reg < 16) { a = S.ssbo[st][b->reg].addr; n = S.ssbo[st][b->reg].size; }
            else if (b->kind == RK_UBO_PTR && b->reg >= 0 && b->reg < 16) { a = S.ubo[st][b->reg].addr; n = S.ubo[st][b->reg].size; }
            else if (b->kind == RK_SBUF_UBO) { a = (uint64_t)ubo_word(st, b->reg, b->off) | (uint64_t)ubo_word(st, b->reg, (int64_t)b->off + 4) << 32; }
            vkpool_t *p = a ? vk_pool_of(a, 1) : NULL;
            if (a && n && (unsigned)st<3 && b->desc==RD_SSBO &&
                (!p || (n>p->hi-a && p->hi<p->end)) && !(b->flags&4)) {
                // Revisit pages and pending writers even if the next draw
                // keeps the same register and shader.
                memo=0;
                uint64_t prefix=a%SB_ALIGN;
                if (n<=UINT64_MAX-prefix && !shader_wmem(S.sh[0]) &&
                    !shader_wmem(S.sh[1]) && !shader_wmem(S.sh[2]) &&
                    vk_bridge_storage(a-prefix,n+prefix,!p,g_set_epoch,&bi[nw])) break;
            }
            if (p) { buf = p->buf; off = a - p->lo;
                uint64_t remaining = p->hi - a;   // vk_pool_of(a, 1) proved a is inside the chunk
                if (n > remaining && p->hi < p->end) vk_cross(1, a, n, p);
                if (!n || n > remaining) n = remaining;
                // bound from the 256-byte boundary below it, the boundary the translator offsets every access from (shader_vk.py SB_ALIGN; a multiple of any device's minimum alignment)
                const VkDeviceSize al = SB_ALIGN; if (V.props.limits.minStorageBufferOffsetAlignment > al) VKRED_ONCE(41, "storage buffer alignment %llu above %llu", (unsigned long long)V.props.limits.minStorageBufferOffsetAlignment, (unsigned long long)al);
                // The aligned prefix is part of the Vulkan descriptor range.
                // The core minimum maxStorageBufferRange is 128 MiB, larger
                // than any SB_ALIGN prefix. Clamp before tracking writes.
                VkDeviceSize prefix=off%al, limit=V.props.limits.maxStorageBufferRange;
                if (n>limit-prefix) n=limit-prefix;
                bi[nw] = (VkDescriptorBufferInfo){buf, p->boff + off - prefix, n + prefix};
                // Honor explicit write reflection even on UBO-pointer
                // bindings. Keep the legacy compute policy and conservatively
                // cover graphics storage writers with incomplete reflection
                // using the cached SPIR-V write classifier. A memo hit keeps
                // the dependency registered by the original collection in
                // the same submission epoch.
                if ((b->flags & 4) || (b->kind != RK_UBO_PTR && (st == 5 || shader_wmem(s)))) { void vk_gpu_wrote(uint64_t a, uint64_t n); vk_gpu_wrote(a, n); }
            } else bi[nw] = (VkDescriptorBufferInfo){vk_zero_buffer(), 0, 65536};
            break; }
        case RK_TEX: case RK_TEX_UBO: case RK_TEX_C2A: {
            int cnt = b->count ? b->count : 32;
            // Twelve 32-entry arrays fill ii; even a scalar after them needs a capacity check, never a truncated write.
            if (nii + (uint32_t)cnt > sizeof ii / sizeof *ii) goto capacity_exceeded;
            for (int k = 0; k < cnt; k++) {
                uint64_t h = b->kind == RK_TEX ? vk_tex_slot_handle(S.tex[st], S.img[st], (unsigned)b->reg) :
                             b->kind == RK_TEX_UBO ? mem_handle(ubo_word(st, b->reg, (int64_t)b->off + 8ll * k)) : (b->off >= 0 ? c2_handle(st, (int64_t)b->off + 8ll * k) : 0);
                g_tex_sseq = b->kind == RK_TEX && b->reg >= 0 && b->reg < 256 ? S.tex_sseq[st][b->reg] : 0;
                int num = tex_desc_for(st, b, h, &ii[nii + k], (unsigned)k, 0);
                if (!ii[nii+k].imageView || !ii[nii+k].sampler) {g_rs_collect=NULL;return VK_NULL_HANDLE;}
                if (num && i < 64) { if (num == 1) g_num_um |= 1ull << i; else g_num_im |= 1ull << i; }
            }
            wr->pImageInfo = &ii[nii]; nii += (uint32_t)cnt; wr->descriptorCount = (uint32_t)cnt; wr->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; nw++;
            continue; }
        case RK_TEXD: case RK_SAMPD: {
            int cnt = b->count ? b->count : 32;
            // Niagara particle factories index live uniform texel-buffer arrays by c2 slots.
            if (b->desc == RD_TBUF) {
                if (cnt > 32 || nbv + (uint32_t)cnt > sizeof bv / sizeof *bv) goto capacity_exceeded;
                for (int k = 0; k < cnt; k++) {
                    uint64_t h = dynslots ? vk_dyn_tex_slot_handle(S.tex[st],(unsigned)k,1) : 0;
                    const view_t *v = NULL; const tex_t *t = NULL;
                    int tid = vk_host_tid(h);
                    bv[nbv + k] = tid && vk_tex_by_id(tid, &v, &t) && t && t->d.target == NVN_TEXTURE_TARGET_BUFFER && !view_num(t, NULL) ? vk_tbuf_view(t, 0) : VK_NULL_HANDLE;
                    if (!bv[nbv + k]) bv[nbv + k] = vk_dummy_tbuf_typed(0,0); // float-only dynamic slots
                    if (!bv[nbv + k]) {g_rs_collect=NULL;return VK_NULL_HANDLE;}
                }
                if (dynslots) { static int noted; if (!noted++) VKLOG("dynamic texel buffer slot arrays enabled (32 entries)"); }
                wr->pTexelBufferView = &bv[nbv]; nbv += (uint32_t)cnt; wr->descriptorCount = (uint32_t)cnt;
                wr->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
                nw++; continue;
            }
            if (cnt > 32 || nii + (uint32_t)cnt > sizeof ii / sizeof *ii) goto capacity_exceeded;
            for (int k = 0; k < cnt; k++) {
                VkDescriptorImageInfo *di = &ii[nii + k]; memset(di, 0, sizeof *di);
                if (b->kind == RK_SAMPD) {
                    int sid = dynslots ? vk_host_sid(S.samp[st][k]) : 0;
                    if (!sid && dynslots) sid = vk_host_sid(S.tex[st][k]);
                    // Same newest-registration semantics; avoid the registry lock on repeats.
                    di->sampler = samp_cached(sid, 0, 0);
                    if (!di->sampler) di->sampler = vk_dummy_sampler();
                } else {
                    uint64_t h = dynslots ? vk_dyn_tex_slot_handle(S.tex[st],(unsigned)k,0) : 0;
                    // Float-only admission and cache identity live in the
                    // resolver. A separate image never resolves a sampler.
                    tex_desc_for(st, b, h, di, (unsigned)k, 0);
                }
                if (b->kind==RK_SAMPD ? !di->sampler : !di->imageView) {g_rs_collect=NULL;return VK_NULL_HANDLE;}
            }
            if (dynslots) { static int noted; if (!noted++) VKLOG("dynamic texture slot arrays enabled (32 entries)"); }
            wr->pImageInfo = &ii[nii]; nii += (uint32_t)cnt; wr->descriptorCount = (uint32_t)cnt;
            wr->descriptorType = b->kind == RK_TEXD ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLER;
            nw++; continue;
        }
        case RK_IMG: case RK_IMG_UBO: {
            if (nii >= sizeof ii / sizeof *ii) goto capacity_exceeded;
            uint64_t h = b->kind == RK_IMG ? (b->reg >= 0 && b->reg < 32 ? S.img[st][b->reg] : 0) : mem_handle(ubo_word(st, b->reg, b->off));
            tex_desc_for(st, b, h, &ii[nii], 0, 1);
            if (!ii[nii].imageView) {g_rs_collect=NULL;return VK_NULL_HANDLE;}
            wr->pImageInfo = &ii[nii++]; wr->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; nw++;
            continue; }
        case RK_TBUF: case RK_TBUF_UBO: case RK_IMG_TBUF: {
            if (nbv >= sizeof bv / sizeof *bv) goto capacity_exceeded;
            uint64_t h = texel_handle(st, b);
            const view_t *v; const tex_t *t = NULL; int tid = vk_host_tid(h);
            int found = tid && vk_tex_by_id(tid, &v, &t) && t && t->d.target == NVN_TEXTURE_TARGET_BUFFER;
            VkBufferView snapshot = found && b->kind != RK_IMG_TBUF && i < 96 &&
                                    g_texel_snapshots[st].serial[i] == t->serial ?
                                    g_texel_snapshots[st].views[i] : VK_NULL_HANDLE;
            bv[nbv] = found ? (snapshot ? snapshot : vk_tbuf_view(t, b->kind == RK_IMG_TBUF)) : VK_NULL_HANDLE;
            if ((g_tracing && g_x_tracepass >= 0) || (st == 5 && g_x_tracepass == -2)) VKLOG("  texel buffer binding %d (kind %d, cbuf %d +%d): handle %#llx → %s format %#x, %u elements at %#llx%s", b->binding, b->kind, b->reg, b->off,
                (unsigned long long)h, t ? "texture" : "no texture", t ? t->d.format : 0, t ? t->d.width : 0, t ? (unsigned long long)(uintptr_t)t->mem : 0ull, bv[nbv] ? "" : " (the dummy: zeros)");
            if (g_pd_state == 1 && g_pd_full)
                surface_texel_buffer(t, bv[nbv], st, b->binding, b->kind == RK_IMG_TBUF, snapshot != VK_NULL_HANDLE);
            if (!bv[nbv]) {
                if(b->kind==RK_IMG_TBUF) bv[nbv]=vk_dummy_storage_tbuf(b->fmt);
                else if(i<96&&s->tbuf_numeric[i]) bv[nbv]=vk_dummy_tbuf_typed(0,s->tbuf_numeric[i]-1);
                else bv[nbv]=vk_dummy_tbuf(0); // unresolved legacy reflection
            }
            else {
                const vkfmt_t *f = vk_fmt(t->d.format);
                int num = view_num(t, NULL);
                if (i < 64) {
                    if (num == 1) g_num_um |= 1ull << i;
                    if (num == 2) g_num_im |= 1ull << i;
                    if (b->kind == RK_IMG_TBUF && f) {
                        // SPIR-V ImageFormat R32f/R32ui/R32i.
                        unsigned expected = f->vk == VK_FORMAT_R32_SFLOAT ? 3 :
                                            f->vk == VK_FORMAT_R32_UINT ? 33 :
                                            f->vk == VK_FORMAT_R32_SINT ? 24 : 0;
                        if (expected && b->fmt != expected) g_num_r32 |= 1ull << i;
                    }
                }
                if (b->kind == RK_IMG_TBUF && f) {
                    // Particle tables are storage texel buffers. Track the
                    // actual view range so copied CPU_UNCACHED pools merge it
                    // and CPU-side uniform reads wait for GPU producers.
                    void vk_gpu_wrote(uint64_t a, uint64_t n);
                    vk_gpu_wrote((uint64_t)(uintptr_t)t->mem, (uint64_t)t->d.width * f->bpb);
                }
            }
            if (!bv[nbv]) {g_rs_collect=NULL;return VK_NULL_HANDLE;}
            wr->pTexelBufferView = &bv[nbv++]; wr->descriptorType = b->kind == RK_IMG_TBUF ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; nw++;
            continue; }
        default: {   // unknown: the descriptor type it was declared with, filled with what reads zero
            if (b->desc == RD_UBO || b->desc == RD_SSBO) bi[nw] = (VkDescriptorBufferInfo){vk_zero_buffer(), 0, 65536};
            else if (b->desc == RD_SAMPLED || b->desc == RD_STORAGE) {
                int cnt = b->count ? b->count : 32;
                if (nii + (uint32_t)cnt > sizeof ii / sizeof *ii) goto capacity_exceeded;
                ii[nii] = (VkDescriptorImageInfo){b->desc == RD_SAMPLED ? vk_dummy_sampler() : VK_NULL_HANDLE, vk_dummy_view(b->dim == 0xff ? 1 : b->dim, b->flags & 1, (b->flags & 2) != 0, b->desc == RD_STORAGE, 0), VK_IMAGE_LAYOUT_GENERAL};
                if (!ii[nii].imageView || (b->desc==RD_SAMPLED && !ii[nii].sampler)) {g_rs_collect=NULL;return VK_NULL_HANDLE;}
                for (int k = 1; k < cnt; k++) ii[nii + k] = ii[nii];
                wr->pImageInfo = &ii[nii]; nii += (uint32_t)cnt; wr->descriptorCount = (uint32_t)cnt;
                wr->descriptorType = b->desc == RD_SAMPLED ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; nw++; continue;
            } else if (b->desc == RD_TBUF || b->desc == RD_STORAGE_TBUF) {
                if (nbv >= sizeof bv / sizeof *bv) goto capacity_exceeded;
                bv[nbv] = b->desc==RD_STORAGE_TBUF ? vk_dummy_storage_tbuf(b->fmt) : vk_dummy_tbuf(0);
                if (!bv[nbv]) {g_rs_collect=NULL;return VK_NULL_HANDLE;}
                wr->pTexelBufferView = &bv[nbv++];
                wr->descriptorType = b->desc == RD_TBUF ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER; nw++; continue; }
            else continue;
        }
        }
        wr->pBufferInfo = &bi[nw]; wr->descriptorType = b->desc == RD_SSBO ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        if (s->dyn[i]) {   // the offset goes to the bind, so the set's content (and its reuse) does not depend on it
            if (bi[nw].offset > UINT32_MAX) VKRED_ONCE(42, "dynamic uniform buffer offset past 4 GB");
            int j = nd++; while (j > 0 && dp[j - 1].b > b->binding) { dp[j] = dp[j - 1]; j--; }
            dp[j].b = b->binding; dp[j].o = (uint32_t)bi[nw].offset; dp[j].i = i; bi[nw].offset = 0; wr->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        }
        nw++;
    }
    if (g_rs_collect) {
        g_rs_collect=NULL;
        float target=st==1 && g_rs_pass_scaled ? g_rs_raster.scale : 1.0f;
        if (rs.failed || ((target!=1.0f || rs.samples.count) &&
            (rs_support<0 || !vk_shader_resolution_support(s,target,rs.samples.entries,rs.samples.count,&bi[rs_support])))) {
            VKLOG("[resolution] unrepresentable stage %d shader %016llx; replay refused",st,(unsigned long long)s->key);
            return VK_NULL_HANDLE;
        }
    }
    for (int j = 0; j < nd; j++) dofs[j] = dp[j].o;
    if (g_tracing) for (int j = 0; j < nd; j++) VKLOG("  stage %d binding %u: dynamic offset %u", st, dp[j].b, dp[j].o);
    if (g_tracing) for (uint32_t i = 0; i < nw; i++) {   // the refused draw (bisection): every descriptor it is given
        const VkWriteDescriptorSet *x = &w[i];
        if (x->pBufferInfo) VKLOG("  stage %d binding %u type %d: buffer %p +%llu size %llu", st, x->dstBinding, x->descriptorType, (void *)x->pBufferInfo->buffer, (unsigned long long)x->pBufferInfo->offset, (unsigned long long)x->pBufferInfo->range);
        else if (x->pImageInfo) for (uint32_t k = 0; k < x->descriptorCount && k < 4; k++) VKLOG("  stage %d binding %u[%u] type %d: view %p sampler %p", st, x->dstBinding, k, x->descriptorType, (void *)x->pImageInfo[k].imageView, (void *)x->pImageInfo[k].sampler);
        else if (x->pTexelBufferView) VKLOG("  stage %d binding %u type %d: texel buffer view %p", st, x->dstBinding, x->descriptorType, (void *)x->pTexelBufferView[0]);
    }
    // the set's content, then an earlier identical set of this submission or a new one
    uint64_t tb1 = diag_timing ? tick() : 0; if (diag_timing) g_ns_set_build += tb1 - tb0;
    uint64_t key[SET_KEY_WORDS], h;
    size_t nk = set_key(key, s->dsl, w, nw, &h);
    if (g_set_key_epoch != g_set_epoch) { g_set_key_used = 0; g_set_key_epoch = g_set_epoch; }
    int cacheable = nk && !g_tracing && !g_x_nosetc;
    // set_key includes the layout handle, and the lookup compares the full key.
    vk_set_cache_entry *entry = cacheable ?
        vk_set_cache_find(g_setc, SETC, g_set_keys, g_set_epoch, h, key, nk, &set) : NULL;
    uint64_t tb2 = diag_timing ? tick() : 0; if (diag_timing) g_ns_set_hash += tb2 - tb1;
    if (set) { g_set_hits++; }
    else { set = vk_alloc_set(s->dsl); g_set_new++;
        for (uint32_t i = 0; i < nw; i++) w[i].dstSet = set;
        vkUpdateDescriptorSets(V.dev, nw, w, 0, NULL);
        if (entry && nk <= SET_KEY_ARENA_WORDS - g_set_key_used) {
            memcpy(g_set_keys + g_set_key_used, key, nk * sizeof *key);
            *entry = (vk_set_cache_entry){h, g_set_epoch, set, g_set_key_used, nk};
            g_set_key_used += nk;
        } else if (cacheable) g_set_key_bypass++;
        if (diag_timing) g_ns_set_new += tick() - tb2; }
    // verify: the same content (hash), integer-texel bindings and dynamic offsets as the memo gave. A lone difference in dofs alone can be a driver segment
    // copied again after its g_drvc entry was taken by another (the memo's copy is as good); anything repeated is a dependency the memo misses
    if (verify && (h != g_smemo[st].h || g_num_um != vum || g_num_im != vim || memcmp(vd, dofs, sizeof *dofs * (size_t)s->ndyn))) { g_set_memo_bad++; static int n;
        if (n++ < 20) VKLOG("[RED] descriptor set memo: stage %d shader %016llx: a fresh set differs from the memo's (hash %016llx / %016llx, um %#llx / %#llx, im %#llx / %#llx, dynamic offsets %s)", st, (unsigned long long)s->key,
                            (unsigned long long)h, (unsigned long long)g_smemo[st].h, (unsigned long long)g_num_um, (unsigned long long)vum, (unsigned long long)g_num_im, (unsigned long long)vim, memcmp(vd, dofs, sizeof *dofs * (size_t)s->ndyn) ? "differ" : "same"); }
    if (memo) { set_memo_t *m = &g_smemo[st];   // (set_memo_ok: at most MEMO_CB constant buffers)
        m->s = s; m->epoch = g_set_epoch; m->bind = g_bind_gen[st]; m->ubo = g_ubo_gen[st]; m->ubd = g_ubd_gen; m->tex = gtex; m->samp = gsamp; m->pool = gpool; m->binst = g_draw_binst;
        m->clear_revision = clear_revision;
        m->scene_scale=rs_scene_active && g_rs_pass_scaled?g_rs_raster.scale:1.0f;
        m->h = h; m->um = g_num_um; m->im = g_num_im; m->set = set; memcpy(m->dofs, dofs, sizeof *dofs * (size_t)s->ndyn); m->ncb = ncb; memcpy(m->ci, mci, (size_t)ncb); memcpy(m->direct,mdirect,(size_t)ncb); memcpy(m->cd, mcd, sizeof *mcd * (size_t)ncb);
        for (int c = 0; c < ncb; c++) {
            unsigned reg = (unsigned)s->b[mci[c]].reg;
            m->crev[c] = reg < 16 ? g_ubo_reg_gen[st][reg] : 0;
            m->cpos[c] = 0xff; for (int j = 0; j < nd; j++) if (dp[j].i == mci[c]) m->cpos[c] = (uint8_t)j;
        } }
    return set;

capacity_exceeded:
    g_rs_collect = NULL;
    atomic_fetch_add_explicit(&g_descriptor_capacity_skips, 1, memory_order_relaxed);
    VKRED_ONCE(196, "descriptor staging capacity exceeded in stage %d shader %016llx; command skipped",
               st, (unsigned long long)s->key);
    return VK_NULL_HANDLE;
}

// ---------------- draws ----------------
// What the draws of the command buffer being recorded set last: a draw that would set the same again records nothing. Vulkan keeps dynamic state and
// bindings for the whole command buffer, across render passes and across pipelines that declare the same dynamic state (every one of ours, build_pipeline);
// a new command buffer (g_cmd_gen, gfx_vk_core.c) starts empty. Xenoblade Chronicles 3 docked: ~1,900 draws a frame, each with 10 dynamic-state calls and
// its binds, most the same as the draw before; the driver's time grows with what is recorded (vkEndCommandBuffer too). DM_VK_X_NOBC=1: everything every draw
extern uint64_t g_cmd_gen;
static struct { uint64_t gen; VkViewport vp; VkRect2D sc; float bc[4]; p_depth_bounds bounds; int sm[2], sw[2], sr[2], line; p_poly_offset po; VkPipelineLayout lay; uint32_t nsets, ndofs;
                VkDescriptorSet sets[5]; uint32_t dofs[3 * 96]; VkBuffer vb[17]; VkDeviceSize vo[17]; VkBuffer ib; VkDeviceSize io; VkIndexType it; } g_bc;

static int bc_fresh(void) { if (g_bc.gen != g_cmd_gen || g_x_nobc || g_bc_stale) { g_bc_stale = 0; memset(&g_bc, 0, sizeof g_bc); g_bc.gen = g_cmd_gen; g_bc.it = (VkIndexType)-1; return 1; } return 0; }
#define BC_SAME(field, val) (!fresh && !memcmp(&g_bc.field, &(val), sizeof g_bc.field))
// Apply only changed faces; combine identical values into one Vulkan command.
#define BC_STENCIL(cmd, field, val) do { \
    int front = fresh || g_bc.field[0] != (val)[0]; \
    int back = fresh || g_bc.field[1] != (val)[1]; \
    if (front && back && (val)[0] == (val)[1]) \
        cmd(cb, VK_STENCIL_FACE_FRONT_AND_BACK, (uint32_t)(val)[0]); \
    else { \
        if (front) cmd(cb, VK_STENCIL_FACE_FRONT_BIT, (uint32_t)(val)[0]); \
        if (back) cmd(cb, VK_STENCIL_FACE_BACK_BIT, (uint32_t)(val)[1]); \
    } \
    if (front || back) memcpy(g_bc.field, (val), sizeof g_bc.field); \
} while (0)
static void bc_index(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkIndexType t) {
    int fresh = bc_fresh(); if (!fresh && g_bc.ib == b && g_bc.io == o && g_bc.it == t) return;
    vkCmdBindIndexBuffer(cb, b, o, t); g_bc.ib = b; g_bc.io = o; g_bc.it = t;
}
static void set_dynamic(VkCommandBuffer cb, int depth_bounds) {
    int fresh = bc_fresh();
    float x = S.vp[0][0], y = S.vp[0][1], w = S.vp[0][2], h = S.vp[0][3];
    if (w == 0 && h == 0) { w = (float)S.pass_w; h = (float)S.pass_h; }
    VkViewport vp = {x, y, w, h, S.dnear, S.dfar};
    if (g_lower_left && !g_flipy) { vp.y = (float)S.pass_h - y; vp.height = -h; }   // lower-left viewports count y from the bottom
    else if (!g_lower_left && g_flipy) { vp.y = y + h; vp.height = -h; }        // clip space y up over the same top-left rectangle
    // Pure negative Y is equivalent to a dynamic viewport flip. Other
    // selectors are handled by the final pre-raster shader variant.
    uint32_t sw; memcpy(&sw,S.vp_sw[0],4);
    if (sw==0x100) { vp.y+=vp.height; vp.height=-vp.height; }
    if (g_rs_pass_scaled) {
        nx_rs_viewport r={vp.x,vp.y,vp.width,vp.height}; nx_rs_scale_viewport(&g_rs_raster,&r);
        vp.x=r.x; vp.y=r.y; vp.width=r.w; vp.height=r.h;
    }
    if (vp.minDepth < 0) vp.minDepth = 0; if (vp.maxDepth > 1) vp.maxDepth = 1;
    if (!BC_SAME(vp, vp)) { vkCmdSetViewport(cb, 0, 1, &vp); g_bc.vp = vp; }
    VkRect2D sc = scissor_rect(); if (!BC_SAME(sc, sc)) { vkCmdSetScissor(cb, 0, 1, &sc); g_bc.sc = sc; }
    { int32_t vx0 = (int32_t)fmaxf(vp.x, 0), vy0 = (int32_t)fmaxf(fminf(vp.y, vp.y + vp.height), 0), vx1 = (int32_t)(vp.x + vp.width), vy1 = (int32_t)fmaxf(vp.y, vp.y + vp.height);   // what this draw can touch
      int32_t x0 = sc.offset.x > vx0 ? sc.offset.x : vx0, y0 = sc.offset.y > vy0 ? sc.offset.y : vy0, x1 = sc.offset.x + (int32_t)sc.extent.width < vx1 ? sc.offset.x + (int32_t)sc.extent.width : vx1, y1 = sc.offset.y + (int32_t)sc.extent.height < vy1 ? sc.offset.y + (int32_t)sc.extent.height : vy1;
      if (x0 < g_pass_bb[0]) g_pass_bb[0] = x0; if (y0 < g_pass_bb[1]) g_pass_bb[1] = y0; if (x1 > g_pass_bb[2]) g_pass_bb[2] = x1; if (y1 > g_pass_bb[3]) g_pass_bb[3] = y1; }
    if (!BC_SAME(bc, S.blendc)) { vkCmdSetBlendConstants(cb, S.blendc); memcpy(g_bc.bc, S.blendc, sizeof g_bc.bc); }
    BC_STENCIL(vkCmdSetStencilCompareMask, sm, S.smask);
    BC_STENCIL(vkCmdSetStencilWriteMask, sw, S.swmask);
    BC_STENCIL(vkCmdSetStencilReference, sr, S.sref);
    if (depth_bounds && (!g_bc.bounds.enable || !BC_SAME(bounds, S.bounds))) {
        vkCmdSetDepthBounds(cb, S.bounds.n, S.bounds.f);
        g_bc.bounds = S.bounds;
    }
    if (!depth_bounds) g_bc.bounds.enable = 0;
    if (!BC_SAME(po, S.pofs)) { vkCmdSetDepthBias(cb, S.pofs.units, S.pofs.clamp, S.pofs.factor); g_bc.po = S.pofs; }
    if (fresh || !g_bc.line) { vkCmdSetLineWidth(cb, 1.0f); g_bc.line = 1; }
}
static int g_no_cull = -1, g_front_ovr = -2;   // DM_VK_FRONT=0|1 forces the Vulkan front face for every draw (0 = clockwise, 1 = counter-clockwise: k.front, build_pipeline); =2 inverts the rule below for every draw (Criterion's games: Burnout
// Paradise culled its ground and showed cars' back faces, NFS Hot Pursuit drew its cars black; the rule suits NEO). -2: not read
// When the driver refuses a submission (vkEndCommandBuffer), the next ones find the draw it refuses: only draws below a limit are recorded, the limit
// bisected between a submission that passed and one that failed; the draw found is logged with its whole state (vk_bisect_result, gfx_vk_core.c)
int g_bis_on, g_bis_lo, g_bis_hi, g_bis_trace = -1, g_bis_var; static int g_draw_i;   // g_bis_var: the change tried on the found draw (1 depth bias values 0, 2 no depth bias, 3 dummy textures, 4 vertex offset 0, 5 zero vertex buffer, 6 a new pass)
static int draw_allowed(void) { int i = g_draw_i++; if (i == g_bis_trace) return g_bis_var == 7 ? 0 : 2;
    return !g_bis_on || i < (g_bis_lo + g_bis_hi) / 2; }
void vk_bisect_reset_count(void) { g_draw_i = 0; }
static int dbg_draw(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_DBG_DRAW"); v = e ? atoi(e) : 0; } return v; }   // debugging: 1 no draw calls, 2 no vertex buffers, 4 no descriptor sets
// a transfer read of 4 bytes of each buffer the addresses are in (outside a render pass, between barriers): see prepare_draw's runs of rasterizer discard
static void rd_read(const uint64_t *a, int n) {
    VkCommandBuffer cb = vk_cmd(); VkBuffer seen[16]; int ns = 0;
    for (int i = 0; i < n; i++) { VkBuffer b, db; VkDeviceSize o, dof; if (!vk_buf_at(a[i], 4, &b, &o)) continue;
        int dup = 0; for (int j = 0; j < ns; j++) dup |= seen[j] == b; if (dup) continue; seen[ns++] = b;
        vk_scratch(4, 4, &db, &dof); VkBufferCopy r = {o, dof, 4}; vk_img_barrier_all(cb); vkCmdCopyBuffer(cb, b, db, 1, &r); vk_img_barrier_all(cb); }
}
// everything a draw needs bound; 0 when the draw cannot be done (logged once per reason)
// A shader that writes memory: a store through a pointer into a storage buffer, a uniform block (only BufferBlock storage can be written) or an image, an image write, an
// atomic other than a load, a memory copy into such a pointer (SPIR-V scanned once). Without its SPIR-V: assumed to write
static int spv_wmem(const uint32_t *w, uint32_t n) {
    if (!w || n < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return 1;
    uint32_t bound = w[3];
    enum { MEMORY_POINTER_TYPE = 1, MEMORY_POINTER = 2 };
    uint8_t *memory = calloc(bound, 1);
    if (!memory) return 1;
    int writes = 0;
    for (uint32_t i = 5; i < n && !writes;) {
        const uint32_t *o = w + i;
        uint32_t op = o[0] & 0xffff, wc = o[0] >> 16;
        if (!wc || wc > n - i) { writes = 1; break; }
        switch (op) {
        case 17:   // OpCapability: untyped pointers have no storage class in the result type.
            if (wc >= 2 && o[1] == 4473) writes = 1;   // UntypedPointersKHR
            break;
        case 32:   // OpTypePointer: Uniform (legacy BufferBlock), Image, StorageBuffer, PhysicalStorageBuffer
            if (wc >= 4 && o[1] < bound && (o[2] == 2 || o[2] == 11 || o[2] == 12 || o[2] == 5349))
                memory[o[1]] = MEMORY_POINTER_TYPE;
            break;
        // Use the pointer result type. The base may itself be a derived pointer
        // or arrive from another block. Non-pointer results leave the map alone.
        case 55: case 57: case 59: case 60: case 61:   // parameters, calls, variables, texel pointers, loads
        case 65: case 66: case 67: case 70: case 5398: // access chains
        case 81: case 83: case 120: case 124: case 169: case 245: case 400: // pointer-valued SSA results
            if (wc >= 3 && o[1] < bound && o[2] < bound && memory[o[1]] == MEMORY_POINTER_TYPE)
                memory[o[2]] = MEMORY_POINTER;
            break;
        case 62: case 63: case 64:   // OpStore, OpCopyMemory, OpCopyMemorySized: destination first
        case 4458: case 5360: case 5368:   // cooperative matrix stores
            writes = wc >= 3 && o[1] < bound && memory[o[1]] == MEMORY_POINTER;
            break;
        case 99:   // OpImageWrite
            writes = 1;
            break;
        default:
            // Atomic loads are read-only. Other atomics may modify memory.
            writes = (op >= 228 && op <= 242) || op == 318 || op == 319 ||
                op == 5614 || op == 5615 || op == 6035;
            break;
        }
        i += wc;
    }
    free(memory);
    return writes;
}
static int shader_wmem(vkshader_t *s) { if (!s) return 0; if (!s->wmem) s->wmem = spv_wmem(s->spv, s->nspv) ? 1 : 2; return s->wmem == 1; }
static int order_feedback(int nst) {   // a stage of the draw samples one of the open pass's attachments (its images by their storage)
    for (int st = 0; st < nst; st++) {
        if (!S.sh[st]) continue;
        if (g_stn[st] > 32) return 1;
        for (int j = 0; j < g_stn[st]; j++) for (int a = 0; a < 9; a++) { const vkimg_t *im = P_att[a].im;
            if (im && im->pool == g_stimg[st][j].pool && g_stimg[st][j].off < im->off + im->size && im->off < g_stimg[st][j].off + g_stimg[st][j].size) return 1; }
    }
    return 0;
}
// DM_VK_TEXBIND=<shader key>[,<key>...]: once per matching pipeline, every texture the draw has bound, with the memory it lives in. vk_tex_by_id answers
// whether a texture is registered and fills the descriptor; the image itself is not made here (making one would upload it): the pool and offset in the
// descriptor are what DM_VK_TEXDUMP=<pool>+<off> takes to write the texture's content out.
static void texbind(const pkey *k) {
    // DM_VK_TEXBIND=<shader key>[,<key>...]  or  DM_VK_TEXBIND=all (every draw that samples something, one group per pixel shader).
    // The handles in the slots are what the draw bound; vk_tex_by_id answers whether a texture is registered and fills its descriptor, without making the
    // image (making one would upload it). The descriptor's pool and offset are what DM_VK_TEXDUMP=<pool>+<off> takes to write the texture's content out.
    static int on = -1, all, nk, nd; static uint64_t keys[8], done[48];
    if (on < 0) {
        on = 0; const char *e = getenv("DM_VK_TEXBIND");
        if (e && (!strcmp(e, "all") || !strcmp(e, "ALL"))) all = on = 1;
        else if (e) { for (char *q = (char *)e; *q && nk < 8; ) { char *nx; uint64_t v = strtoull(q, &nx, 16); if (nx == q) break; keys[nk++] = v; q = *nx == ',' ? nx + 1 : nx; } on = nk > 0; }
        if (on) VKLOG("texbind: %s, first draw's shaders %016llx %016llx", all ? "every draw with textures" : "the named shaders", (unsigned long long)k->key[0], (unsigned long long)k->key[1]);
    }
    if (!on) return;
    if (!all) {
        int hit = 0; for (int i = 0; i < nk; i++) if (keys[i] == k->key[0] || keys[i] == k->key[1]) hit = 1; if (!hit) return;
    } else {   // a draw that samples nothing, or only single-level render targets, is post-process or UI, not a material: skip it, so the groups are the game's textures
        int mipped = 0;
        for (int st = 0; st < 3 && !mipped; st++) for (int slot = 0; slot < 256 && !mipped; slot++) {
            uint64_t h = vk_tex_slot_handle(S.tex[st], S.img[st], (unsigned)slot); if (!h) continue;
            int tid = vk_host_tid(h); const view_t *v = NULL; const tex_t *t = NULL;
            if (tid && vk_tex_by_id(tid, &v, &t) && t && t->d.levels > 1) mipped = 1;
        }
        if (!mipped) return;
    }
    uint64_t sig = k->key[1] ? k->key[1] : k->key[0];   // one group per pixel shader (per vertex shader for a depth-only draw)
    for (int i = 0; i < nd; i++) if (done[i] == sig) return;
    if (nd >= 48) return; done[nd++] = sig;
    // DM_VK_TEXBIND_DUMP=<group>: write that group's first mipmapped texture's storage, block-linear as the GPU has it. The pool pointer changes every launch, so
    // DM_VK_TEXDUMP=<pool>+<off> cannot be aimed at a texture seen in an earlier run; this and the descriptor in the log let it be deswizzled offline
    const char *de = getenv("DM_VK_TEXBIND_DUMP"); int dump_group = de && *de ? atoi(de) : -1, dumped = 0;
    for (int st = 0; st < 3; st++) for (int slot = 0; slot < 256; slot++) {
        uint64_t h = vk_tex_slot_handle(S.tex[st], S.img[st], (unsigned)slot); if (!h) continue;
        int tid = vk_host_tid(h); const view_t *v = NULL; const tex_t *t = NULL;
        if (!tid || !vk_tex_by_id(tid, &v, &t) || !t) { VKLOG("texbind %016llx/%016llx stage %d slot %d: handle %#llx, not registered", (unsigned long long)k->key[0], (unsigned long long)k->key[1], st, slot, (unsigned long long)h); continue; }
        VKLOG("texbind %016llx/%016llx stage %d slot %d id %d: %ux%u nvn format %#x target %d levels %u flags %#x stride %u serial %llu pool %p+%#llx size %#llx",
              (unsigned long long)k->key[0], (unsigned long long)k->key[1], st, slot, tid, t->d.width, t->d.height, t->d.format, t->d.target,
              t->d.levels, t->d.flags, t->d.stride, (unsigned long long)t->serial, t->pool, (unsigned long long)t->off, (unsigned long long)t->L.size);
        int dump_this = de && (!strcmp(de, "all") ? (slot < 6) : ((int)nd - 1 == dump_group && t->d.levels > 1));
        if (dump_this && t->mem && t->L.size && !(de && strcmp(de, "all") && dumped)) {
            const char *root = getenv("DM_ROOT"); char path[1024];
            snprintf(path, sizeof path, "%s/texbind_%016llx_%016llx_s%d.bin", root ? root : ".", (unsigned long long)k->key[0], (unsigned long long)k->key[1], slot);
            FILE *df = fopen(path, "wb");
            if (df) { fwrite(t->mem, 1, t->L.size, df); fclose(df);
                VKLOG("texbind dump: %s: %llu bytes, %ux%u nvn format %#x levels %u flags %#x (deswizzle block-linear with these)", path, (unsigned long long)t->L.size, t->d.width, t->d.height, t->d.format, t->d.levels, t->d.flags); }
            else VKLOG("texbind dump: cannot write %s", path);
            dumped = 1;   // (single-texture mode: one per group)
        }
    }
}
static pkey g_input_key; // last prepared indexed draw, only while input diagnostics are armed
// Descriptor ranges include the alignment prefix. Unknown, cross-chunk
// and virtual bindings require restoration before descriptor collection.
static int resolution_preflight_buffer_binding(int st,const dmsv_bind *b) {
    if (b->reg<0 || b->reg>=16) return 0;
    int uniform=b->kind==RK_CBUF;
    if (uniform ? b->desc!=RD_UBO : b->desc!=RD_SSBO) return 0;
    const p_bind_buf *u=b->kind==RK_SBUF?&S.ssbo[st][b->reg]:&S.ubo[st][b->reg];
    if (!u->addr) return 1; // stage_set uses its zero-buffer fallback
    uint64_t n=u->size;
    if (uniform) n=!n || n>65536?65536:n;
    if (!n) return 0;
    vkpool_t *p=vk_pool_of(u->addr,1);
    uint64_t align=uniform?V.props.limits.minUniformBufferOffsetAlignment:SB_ALIGN;
    if (!p || !p->buf || !align || (p->flags&NVN_MEMORY_POOL_FLAGS_VIRTUAL) || p->boff%align ||
        (!uniform && V.props.limits.minStorageBufferOffsetAlignment>SB_ALIGN)) return 0;
    uint64_t start,size;
    return nx_rs_buffer_span(p->lo,p->hi,u->addr,n,align,&start,&size) &&
        vk_rs_preflight_buffer(start,size);
}
// Native-only bindings can coexist with a scaled group when every
// resolved resource is independently disjoint. Enumerate the exact same
// slots as stage_set; a dynamic array must NEVER expose a scaled owner.
// Return 0 for a different binding class, +1 for a proved native binding,
// or -1 when it cannot be proved. Both lookahead and actual replay use this.
typedef int (*rs_native_check)(const tex_t *,const view_t *,int,void *);
static int resolution_native_binding(const dmsv_bind *b,const uint64_t *tex,const uint64_t *img,
                                     int compute,int dynamic,rs_native_check check,void *ctx) {
    if (b->kind==RK_SAMPD)
        return b->desc==RD_SAMPLER && b->count<=32 && b->samp!=RS_UBO?1:-1;
    int array=b->kind==RK_TEXD;
    int storage=b->kind==RK_IMG_TBUF;
    if (!array && b->kind!=RK_TBUF && !storage) return 0;
    int texel=b->desc==RD_TBUF || b->desc==RD_STORAGE_TBUF;
    if (b->samp==RS_UBO) return -1;
    if (array) {
        if (b->count>32 || (b->desc!=RD_IMAGE && b->desc!=RD_TBUF)) return -1;
        // Profile-disabled arrays are all dummy descriptors.
        if (!dynamic) return 1;
    } else if (b->count!=1 || b->reg<0 || b->reg>=(storage?32:256) ||
               (storage?(!compute || b->desc!=RD_STORAGE_TBUF):b->desc!=RD_TBUF)) return -1;
    unsigned count=array?(b->count?b->count:32):1;
    for (unsigned i=0;i<count;i++) {
        uint64_t h=array?vk_dyn_tex_slot_handle(tex,i,texel):
            storage?img[b->reg]:vk_tex_slot_handle(tex,img,(unsigned)b->reg);
        int tid=vk_host_tid(h);
        if (!tid) { if (storage) return -1; continue; }
        const tex_t *t=NULL; const view_t *v=NULL;
        if (!vk_tex_by_id(tid,&v,&t) || !t || !check(t,v,texel,ctx)) return -1;
    }
    return 1;
}
static int resolution_texel_span(const tex_t *t,const view_t *v,uint64_t *addr,uint64_t *bytes) {
    const vkfmt_t *f=t?vk_fmt(t->d.format):NULL;
    if (!t || v || !t->pool || (t->pool->flags&NVN_MEMORY_POOL_FLAGS_VIRTUAL) ||
        t->d.target!=NVN_TEXTURE_TARGET_BUFFER || !f || !f->bpb || !t->mem ||
        !t->d.width || t->d.width>V.props.limits.maxTexelBufferElements) return 0;
    *addr=(uintptr_t)t->mem; *bytes=(uint64_t)t->d.width*f->bpb;
    return *bytes<=UINT64_MAX-*addr;
}
static int resolution_raw_span(uint64_t,uint64_t,int);
static int resolution_native_preflight(const tex_t *t,const view_t *v,int texel,void *ctx) {
    (void)ctx;
    if (texel) {
        uint64_t addr,bytes;
        return resolution_texel_span(t,v,&addr,&bytes) && resolution_raw_span(addr,bytes,0);
    }
    nx_rs_draw_extent extent;
    return t->d.target!=NVN_TEXTURE_TARGET_BUFFER && vk_rs_preflight_view(t,v,0,&extent)==0;
}
static int resolution_preflight_stages(int target_scaled) {
    for (int st=0;st<3;st++) {
        vkshader_t *s=S.sh[st];
        if (!s || (st==1 && S.rast_discard)) continue;
        if (st==2 || s->nbind<0 || s->nbind>96 || (s->nbind && !s->b) ||
            shader_wmem(s) || !nx_rs_compute_logical(s->spv,s->nspv)) return 0;
        int support=0, sample_scaled=0;
        for (unsigned i=0;i<s->nbind;i++) {
            const dmsv_bind *b=&s->b[i];
            int native=resolution_native_binding(b,S.tex[st],S.img[st],0,DM_GAME_TEX_DYN_SLOTS,resolution_native_preflight,NULL);
            if (native) { if (native<0) return 0; continue; }
            if (b->samp==RS_UBO) return 0; // CPU-decoded sampler handle
            switch (b->kind) {
            case RK_SUPPORT: case RK_C1: case RK_DRV:
                if (b->count!=1 || b->desc!=RD_UBO) return 0;
                if (b->kind==RK_SUPPORT) support=1;
                break;
            case RK_CBUF: case RK_SBUF: case RK_UBO_PTR:
                if (b->count!=1 || !resolution_preflight_buffer_binding(st,b)) return 0;
                break;
            case RK_TEX: {
                // Dynamic handles may themselves read aliased guest bytes.
                if (b->count!=1 || b->desc!=RD_SAMPLED || b->reg<0 || b->reg>=256) return 0;
                uint64_t handle=vk_tex_slot_handle(S.tex[st],S.img[st],(unsigned)b->reg);
                int tid=vk_host_tid(handle);
                const view_t *v=NULL; const tex_t *t=NULL;
                if (!tid) break;
                if (!vk_tex_by_id(tid,&v,&t) || !t) return 0;
                unsigned slot=0,flags=0;
                int supported=b->dim==1 && !(b->flags&3) &&
                    vk_shader_resolution_binding(s,b->binding,&slot,&flags) &&
                    slot!=NX_RS_REF_UNKNOWN && !(flags&(NX_RS_REF_UNSUPPORTED|NX_RS_REF_WRITES));
                nx_rs_draw_extent ext;
                int r=vk_rs_preflight_sampled_view(t,v,supported,&ext);
                if (r==2) return 0;
                sample_scaled |= r==1;
                break;
            }
            default: return 0; // storage, texel buffers and unresolved descriptors
            }
        }
        if ((sample_scaled || (target_scaled && st==1)) && (!support || !s->refl_extra_len)) return 0;
    }
    return 1;
}
// Vertex and indirect-index bindings have no Vulkan bound size. Check the
// backing chunk tail, not the guest's nominal vertex range. Unknown ranges
// and transform feedback must not coexist with scaled owners.
static int resolution_raw_span(uint64_t addr,uint64_t bytes,int tail) {
    if (!addr) return 0;
    vkpool_t *p=vk_pool_of(addr,1);
    if (!p || !p->buf || (p->flags&NVN_MEMORY_POOL_FLAGS_VIRTUAL) || addr<p->lo || addr>=p->hi) return 0;
    if (tail) bytes=p->hi-addr;
    if (!bytes || bytes>p->hi-addr) return 0;
    return vk_rs_preflight_buffer(addr,bytes);
}
// Match the vertex input locations used by prepare_draw and vertex
// padding. Retain full backing-tail checks for potentially read streams.
static unsigned resolution_vertex_streams(unsigned inputs,const uint32_t attrs[16]) {
    unsigned streams=0;
    for (unsigned i=0;i<16;i++) if (inputs&(1u<<i)) {
        va_st a;memcpy(&a,&attrs[i],sizeof a);
        if (!a.fmt) continue;
        if (a.stream>=16) return 0xffffu;
        streams|=1u<<a.stream;
    }
    return streams;
}
static int resolution_draw_inputs(uint64_t index,int index_type,int count,int indexed,
                                  uint64_t indirect,uint64_t mdi_count,int mdi_i,int mdi_max,int mdi_stride) {
    if (g_tf_on) return 0;
    unsigned streams=S.sh[0]?resolution_vertex_streams(S.sh[0]->local[0],S.vattr):0xffffu;
    for (unsigned i=0;i<16;i++) {
        if ((streams&(1u<<i)) && S.vbuf[i].address && !resolution_raw_span(S.vbuf[i].address,0,1)) return 0;
    }
    if (indexed) {
        if (index_type<0 || index_type>2 || count<0) return 0;
        uint64_t bytes=(uint64_t)(unsigned)count << index_type;
        if (!resolution_raw_span(index,bytes,indirect!=0)) return 0;
    }
    uint64_t bytes;
    return nx_rs_indirect_span(indexed,indirect,mdi_count,mdi_i,mdi_max,mdi_stride,&bytes) &&
        (!mdi_count || resolution_raw_span(mdi_count,4,0)) &&
        (!indirect || resolution_raw_span(indirect,bytes,0));
}
static void resolution_draw_preflight(uint64_t index,int index_type,int count,int indexed,
                                      uint64_t indirect,uint64_t mdi_count,int mdi_i,int mdi_max,int mdi_stride) {
    int scaled;
    if (!resolution_draw_inputs(index,index_type,count,indexed,indirect,mdi_count,mdi_i,mdi_max,mdi_stride) ||
        !resolution_preflight_targets(&scaled) || !resolution_preflight_stages(scaled))
        resolution_restore_before_recording();
}
static struct {
    vk_gsr2 *ctx;
    VkExtent2D input, output;
    uint64_t retire, ticket, epoch, retry_after;
    uint64_t pending_budget_ticket;
    VkQueryPool queries;
    dm_flow_budget policy;
    struct {
        uint64_t fence, ticket, source_ticket, generation;
        float budget_ms;
    } slots[VK_GSR2_SLOTS];
    dm_flow_feedback_view feedback;
    dm_guest_flow_costs costs;
    uint64_t feedback_since,lifecycle_epoch;
    uint32_t feedback_cadence_us,surface_epoch;
    int docked;
    unsigned slot, failures, missing_timestamps;
    int pending, drawn, active;
} guest_flow;

static dm_flow_feedback guest_flow_feedback=DM_FLOW_FEEDBACK_INIT;
static _Atomic uint32_t guest_flow_surface_epoch;
extern uint64_t dm_front_lifecycle_epoch(void);

void vk_guest_flow_surface_reset(void) {
    atomic_fetch_add_explicit(&guest_flow_surface_epoch, 1, memory_order_relaxed);
}

void vk_guest_flow_feedback(uint64_t source_ticket,uint64_t lifecycle_epoch,uint32_t cadence_us,int stressed) {
    dm_flow_feedback_publish(&guest_flow_feedback,source_ticket,lifecycle_epoch,cadence_us,stressed);
}
void vk_guest_flow_external_cost(uint64_t source_ticket,uint64_t lifecycle_epoch,double ms) {
    dm_flow_feedback_external(&guest_flow_feedback,source_ticket,lifecycle_epoch,ms);
}
void vk_guest_flow_display_cost(uint64_t source_ticket,uint64_t lifecycle_epoch,double ms) {
    dm_flow_feedback_display(&guest_flow_feedback,source_ticket,lifecycle_epoch,ms);
}

static void guest_flow_release_resources(void) {
    vk_gsr2_destroy(guest_flow.ctx);
    guest_flow.ctx = NULL;
    if (guest_flow.queries) vkDestroyQueryPool(V.dev, guest_flow.queries, NULL);
    guest_flow.queries = VK_NULL_HANDLE;
    guest_flow.missing_timestamps = 0;
    memset(guest_flow.slots, 0, sizeof guest_flow.slots);
    memset(&guest_flow.costs, 0, sizeof guest_flow.costs);
}
static void guest_flow_drop(void) {
    guest_flow_release_resources();
    dm_flow_budget_invalidate(&guest_flow.policy);
}
// The replay queue's completed serial covers both the temporal producer
// and its consuming draw. Never destroy a pending command's resources.
static int guest_flow_trim_critical(uint64_t done) {
    if (!guest_flow.ctx || guest_flow.pending || guest_flow.retire > done) return 0;
    guest_flow_release_resources();
    if (guest_flow.active) ++guest_flow.epoch;
    guest_flow.active = 0;
    dm_flow_budget_retire_samples(&guest_flow.policy);
    return 1;
}

// Opt-in until physical GPU timing demonstrates a sustained benefit.
// One full-grid reconstruction per guest frame, at most two retired images.
static struct {
    vk_replay_easu_pass *pass;
    uint64_t ticket;
    unsigned slot;
    int pending;
} guest_easu;

static int guest_staged_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("DM_VK_GUEST_STAGED_FSR");
        enabled = value && !strcmp(value,"auto") ? 2 : value && !strcmp(value,"1");
    }
    return enabled;
}

// A single independently retired query pair avoids waits and unbounded
// sampling. Only actual, single-draw passes contribute to the comparison.
static struct {
    dm_easu_policy policy;
    VkQueryPool queries;
    uint64_t fence, ticket, generation, pass;
    unsigned sharpness;
    int failed, recording, ended, drawn, mark_draw, mode;
} easu_timing;

static void guest_staged_timing_end(VkCommandBuffer cb) {
    if (!easu_timing.recording || easu_timing.ended ||
        easu_timing.pass!=(uint64_t)g_sub_pass || !easu_timing.drawn ||
        g_pass_draws!=1) return;
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,easu_timing.queries,1);
    easu_timing.ended=1;
}

static void guest_staged_timing_submit(int accepted,uint64_t fence) {
    if (!easu_timing.recording) return;
    easu_timing.recording=0;
    easu_timing.mark_draw=0;
    easu_timing.ended=accepted && easu_timing.ended;
    // Rejected commands can still have earlier submitted parts. Protect
    // the query pair until the whole submission's retirement fence.
    easu_timing.fence=fence;
}

static void guest_staged_timing_collect(uint64_t now) {
    if (!easu_timing.fence || easu_timing.fence>vk_fence_done()) return;
    uint64_t stamps[2];
    unsigned us=0;
    if (easu_timing.ended &&
        vkGetQueryPoolResults(V.dev,easu_timing.queries,0,2,sizeof stamps,stamps,
            sizeof stamps[0],VK_QUERY_RESULT_64_BIT)==VK_SUCCESS) {
        uint64_t mask=V.timestamp_bits>=64?UINT64_MAX:(UINT64_C(1)<<V.timestamp_bits)-1;
        double elapsed=(double)((stamps[1]-stamps[0])&mask)*V.props.limits.timestampPeriod/1000.0;
        if (elapsed>=1.0 && elapsed<=100000.0) us=(unsigned)(elapsed+0.5);
    }
    if (easu_timing.generation==easu_timing.policy.generation) {
        if (!us || now-easu_timing.ticket>60) dm_easu_policy_block(&easu_timing.policy,now);
        else dm_easu_policy_observe(&easu_timing.policy,easu_timing.generation,
                 easu_timing.ticket,easu_timing.mode,us);
    }
    easu_timing.fence=0;
}

// Use only a joined observation from the current lifecycle and cadence.
// A missing or contended snapshot must never grant optional GPU work.
static int guest_staged_headroom(const dm_fg_pressure_report *pressure,uint64_t epoch,
        uint32_t *cadence) {
    *cadence=0;
    if (pressure->fresh && pressure->thermal>=2) return DM_EASU_BUDGET_STRESSED;
    if (!pressure->fresh || pressure->thermal<0) return DM_EASU_BUDGET_UNKNOWN;
    const uint64_t source=vk_replay_current_source();
    dm_flow_feedback_view view={0};
    if (!source || !dm_flow_feedback_read(&guest_flow_feedback,source,epoch,&view))
        return DM_EASU_BUDGET_UNKNOWN;
    for (unsigned i=view.count;i;--i) {
        const dm_flow_feedback_row *row=&view.rows[i-1];
        if (!dm_flow_feedback_fresh(row,source,epoch)) continue;
        if (!*cadence) {
            if (row->stressed) return DM_EASU_BUDGET_STRESSED;
            if (!row->cadence_us) return DM_EASU_BUDGET_UNKNOWN;
            *cadence=row->cadence_us;
        }
        if ((row->cadence_us+500u)/1000u!=(*cadence+500u)/1000u) break;
        if (row->stressed) return DM_EASU_BUDGET_STRESSED;
        if (!row->external_known || !row->display_known) continue;
        uint32_t period=row->cadence_us<*cadence?row->cadence_us:*cadence;
        return dm_easu_headroom_gate(pressure->fresh,pressure->thermal,row->stressed,period,
            vk_replay_source_ms(row->ticket),row->external_known,row->external_ms,
            row->display_known,row->display_ms);
    }
    return DM_EASU_BUDGET_UNKNOWN;
}

// Automatic staged work and its paired timing probes share the recovery
// window until the final replay fence retires. Forced A/B mode is unchanged.
static struct {
    uint64_t fence;
    int reserved;
} guest_staged_recovery;

static void guest_staged_recovery_collect(void) {
    if (guest_staged_recovery.reserved && guest_staged_recovery.fence &&
        guest_staged_recovery.fence<=vk_fence_done()) {
        guest_staged_recovery.fence=0;
        guest_staged_recovery.reserved=0;
        vk_quality_recovery_staged_finish();
    }
}

static int guest_staged_recovery_begin(void) {
    if (guest_staged_recovery.reserved || !vk_quality_recovery_staged_begin()) return 0;
    guest_staged_recovery.reserved=1;
    return 1;
}

static void guest_staged_recovery_submit(uint64_t fence) {
    // Earlier replay parts can have been submitted even on rejection.
    // Keep the reservation until the final fence, not consumer acceptance.
    if (guest_staged_recovery.reserved && !guest_staged_recovery.fence)
        guest_staged_recovery.fence=fence;
}

static int guest_staged_choose(VkCommandBuffer cb,const pkey *key) {
    if (guest_staged_enabled()!=2) return 1;
    guest_staged_recovery_collect();
    const uint64_t now=g_tex_frame+1;
    const unsigned sharpness=(unsigned)dm_fsr_sharpness();
    const uint64_t epoch=dm_front_lifecycle_epoch();
    dm_easu_policy_advance(&easu_timing.policy,now);
    dm_fg_pressure_report pressure=vk_fg_pressure_snapshot();
    uint32_t cadence=0;
    int budget=dm_recon_pressure_critical(&pressure)?DM_EASU_BUDGET_STRESSED:
        guest_staged_headroom(&pressure,epoch,&cadence);
    if (budget!=DM_EASU_BUDGET_READY) {
        if (budget==DM_EASU_BUDGET_STRESSED && easu_timing.policy.valid)
            dm_easu_policy_block(&easu_timing.policy,now);
        // Retire completed query ownership even during a missing/stressed
        // sample; never publish a timing preference from an unsafe interval.
        if (easu_timing.fence && easu_timing.fence<=vk_fence_done()) {
            easu_timing.fence=0;
            easu_timing.ended=0;
        }
        return 0;
    }
    const uint32_t geometry[]={g_guest_scene.extent.width,g_guest_scene.extent.height,
        P_att[0].w,P_att[0].h,sharpness,(cadence+500u)/1000u};
    uint64_t workload=fnv(1469598103934665603ull,key,sizeof *key);
    workload=fnv(workload,geometry,sizeof geometry);
    workload=fnv(workload,&epoch,sizeof epoch);
    dm_easu_policy_workload(&easu_timing.policy,workload);
    guest_staged_timing_collect(now);
    if (!V.timestamp_bits || easu_timing.failed) return 0;
    if (guest_staged_recovery.reserved) return 0;
    if (easu_timing.recording || easu_timing.fence || easu_timing.ticket==now) return 0;
    const int probe=dm_easu_policy_probe(&easu_timing.policy,now);
    if (!probe) return easu_timing.policy.preferred && guest_staged_recovery_begin();
    if (!easu_timing.queries) {
        VkQueryPoolCreateInfo info={VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,NULL,0,VK_QUERY_TYPE_TIMESTAMP,2};
        if (vkCreateQueryPool(V.dev,&info,NULL,&easu_timing.queries)) {
            easu_timing.failed=1;
            return 0;
        }
    }
    // A denied peer reservation is not a failed timing sample. Record no query.
    if (!guest_staged_recovery_begin()) return 0;
    vkCmdResetQueryPool(cb,easu_timing.queries,0,2);
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,easu_timing.queries,0);
    easu_timing.recording=1;
    easu_timing.drawn=easu_timing.ended=0;
    easu_timing.mark_draw=1;
    easu_timing.mode=probe;
    easu_timing.ticket=now;
    easu_timing.generation=easu_timing.policy.generation;
    easu_timing.pass=(uint64_t)g_sub_pass+1;
    easu_timing.sharpness=sharpness;
    return probe==DM_EASU_STAGED;
}

static void guest_staged_submitted(int accepted, uint64_t fence) {
    guest_staged_recovery_submit(fence);
    guest_staged_timing_submit(accepted,fence);
    if (!guest_easu.pending) return;
    // The producer may have been recorded even when the consumer was skipped.
    // Retire by the whole submission, not by whether the guest draw executed.
    if (vk_replay_easu_pass_finish(guest_easu.pass,guest_easu.slot,accepted,fence))
        guest_easu.pending = 0;
}

static void guest_staged_source_trim(void) {
    if (!guest_easu.pass && !easu_timing.policy.valid) return;
    uint64_t now=g_tex_frame+1;
    if (dm_spatial_mode()!=SP_FSR1 || dm_fsr_sharpness()<=0) {
        if (easu_timing.policy.valid) {
            dm_easu_policy_block(&easu_timing.policy,now);
            easu_timing.policy.valid=0;
        }
        if (guest_easu.pass && !guest_easu.pending &&
            vk_replay_easu_pass_destroy(guest_easu.pass,vk_fence_done())) guest_easu.pass=NULL;
        return;
    }
    dm_easu_policy_advance(&easu_timing.policy,now);
    dm_fg_pressure_report pressure=vk_fg_pressure_snapshot();
    if (dm_recon_pressure_critical(&pressure)) {
        if (easu_timing.policy.valid) dm_easu_policy_block(&easu_timing.policy,now);
        if (guest_easu.pass && !guest_easu.pending) vk_replay_easu_pass_trim(guest_easu.pass,vk_fence_done());
    }
}

static int guest_staged_admit(void) {
    if (!guest_staged_enabled() || dm_fsr_sharpness()<=0 || guest_easu.pending ||
        guest_easu.ticket==g_tex_frame+1 || !g_guest_scene.image || !g_guest_sample_view ||
        S.pass_open!=2 || P_ri.layerCount!=1 || P_ca[0].storeOp!=VK_ATTACHMENT_STORE_OP_STORE ||
        g_pd_state || g_sc.usage || g_rs_audit || g_x_tracepass!=-1 || !V.has_dynrender)
        return 0;
    VkExtent2D ow={P_att[0].w,P_att[0].h};
    VkRect2D sc=scissor_rect();
    if (sc.offset.x || sc.offset.y || sc.extent.width!=ow.width || sc.extent.height!=ow.height ||
        P_ri.renderArea.offset.x || P_ri.renderArea.offset.y ||
        P_ri.renderArea.extent.width!=ow.width || P_ri.renderArea.extent.height!=ow.height ||
        S.vp[0][0]!=0 || S.vp[0][1]!=0 ||
        !((S.vp[0][2]==0 && S.vp[0][3]==0) ||
          (S.vp[0][2]==(float)ow.width && S.vp[0][3]==(float)ow.height))) return 0;
    return vk_replay_current_source()!=0 && !(dm_front_lifecycle_epoch()&1u);
}

static VkDescriptorSet guest_staged_record(VkCommandBuffer cb) {
    dm_fg_pressure_report pressure=vk_fg_pressure_snapshot();
    uint64_t done=vk_fence_done();
    if (dm_recon_pressure_critical(&pressure)) {
        if (guest_easu.pass) vk_replay_easu_pass_trim(guest_easu.pass,done);
        return VK_NULL_HANDLE;
    }
    VkDeviceSize heap=0;
    for (uint32_t i=0;i<V.mem.memoryHeapCount;i++)
        if ((V.mem.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) &&
            V.mem.memoryHeaps[i].size>heap) heap=V.mem.memoryHeaps[i].size;
    VkDeviceSize budget=dm_recon_budget(heap);
    if (budget>32*DM_RECON_MIB) budget=32*DM_RECON_MIB;
    VkExtent2D ow={P_att[0].w,P_att[0].h};
    if (!budget || (uint64_t)ow.width*ow.height>budget/4) return VK_NULL_HANDLE;
    VkDescriptorSetLayout layout=guest_staged_layout();
    if (!layout) return VK_NULL_HANDLE;
    static VkSampler sampler;
    if (!sampler) {
        VkSamplerCreateInfo si={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter=VK_FILTER_LINEAR,.minFilter=VK_FILTER_LINEAR,
            .mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        if (vkCreateSampler(V.dev,&si,NULL,&sampler)) return VK_NULL_HANDLE;
    }
    // Reserve the consuming descriptor BEFORE recording anything. The
    // submission pool owns it through retirement, just like the guest sets.
    VkDescriptorSet set=vk_alloc_set(layout);
    if (!set) return VK_NULL_HANDLE;
    if (!guest_easu.pass) guest_easu.pass=vk_replay_easu_pass_create();
    if (!guest_easu.pass) return VK_NULL_HANDLE;
    vk_gsr2_output output;
    unsigned slot;
    if (!vk_replay_easu_pass_record(guest_easu.pass,cb,g_guest_sample_view,g_guest_scene.extent,ow,
            budget,g_tex_frame+1,done,0,&slot,&output)) return VK_NULL_HANDLE;
    guest_easu.slot=slot;
    guest_easu.ticket=g_tex_frame+1;
    guest_easu.pending=1;
    // The helper binds private graphics state before the deferred guest pass.
    S.bound_pipe=VK_NULL_HANDLE;
    g_bc_stale=1;
    VkDescriptorImageInfo images[]={
        {sampler,g_guest_sample_view,VK_IMAGE_LAYOUT_GENERAL},
        {sampler,output.view,output.layout},
    };
    VkWriteDescriptorSet writes[]={
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,set,0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&images[0]},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,set,1,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&images[1]},
    };
    vkUpdateDescriptorSets(V.dev,2,writes,0,NULL);
    return set;
}

// Replay-owned source boundary: even a frame without a certified temporal
// draw can retire a previously allocated graph. No wait or allocation.
static void transfer_image_trim(void);
void vk_guest_flow_source_trim(uint64_t source_ticket) {
    if (source_ticket) transfer_image_trim();
    if (source_ticket) guest_staged_recovery_collect();
    if (source_ticket) guest_staged_source_trim();
    if (!source_ticket || !guest_flow.ctx || guest_flow.pending) return;
    dm_fg_pressure_report pressure=vk_fg_pressure_snapshot();
    if (dm_flow_budget_block_critical(&guest_flow.policy,source_ticket,
            dm_recon_pressure_critical(&pressure)) &&
        guest_flow_trim_critical(vk_fence_done()))
        guest_flow.feedback_since=source_ticket;
}

// The presentation thread receives this as a conservative hint. A submitted
// replay draw may have applied the slider before later composition.
unsigned vk_guest_reconstruction_flags(void) {
    uint64_t ticket = g_tex_frame + 1;
    return spatial_replay_pack(g_guest_sharpen_submitted == ticket ? g_guest_sharpness_submitted : 0,
                               g_guest_temporal_submitted == ticket);
}

void vk_guest_flow_submitted(int accepted, uint64_t fence) {
    guest_staged_submitted(accepted,fence);
    // A dropped command buffer may never have stored its certified clear.
    if (!accepted) g_guest_rejected_submit = fence;
    if (accepted && g_guest_sharpen_pending) {
        g_guest_sharpen_submitted = g_guest_sharpen_pending;
        g_guest_sharpness_submitted = g_guest_sharpness_pending;
    }
    g_guest_sharpen_pending = 0;
    g_guest_sharpness_pending = 0;
    if (guest_flow.pending) {
        int commit = accepted && guest_flow.drawn;
        vk_gsr2_commit(guest_flow.ctx, commit);
        if (commit) {
            g_guest_temporal_submitted = guest_flow.ticket;
            // Recording alone is not a recovery success. Only the accepted
            // temporal consumer may clear cooldown and publish its new generation.
            if (dm_flow_budget_allow(&guest_flow.policy,guest_flow.pending_budget_ticket))
                guest_flow.slots[guest_flow.slot].generation=guest_flow.policy.generation;
        }
        guest_flow.pending_budget_ticket=0;
        guest_flow.retire = guest_flow.slots[guest_flow.slot].fence = fence;
        if (!commit) guest_flow.slots[guest_flow.slot].ticket = 0;
        guest_flow.pending = guest_flow.drawn = 0;
    }
    if (guest_flow.ctx && dm_spatial_mode() != SP_SGSR2) {
        if (guest_flow.active) ++guest_flow.epoch;
        guest_flow.active = 0;
        dm_flow_budget_invalidate(&guest_flow.policy);
        if (guest_flow.retire <= vk_fence_done()) guest_flow_drop();
    }
}

static unsigned guest_flow_slot(uint64_t done,uint64_t ticket,unsigned *backlog) {
    unsigned reuse = VK_GSR2_SLOTS, oldest = VK_GSR2_SLOTS;
    *backlog = 0;
    for (unsigned i = 0; i < VK_GSR2_SLOTS; i++) {
        if (guest_flow.slots[i].fence > done) {
            ++*backlog;
            continue;
        }
        if (!guest_flow.slots[i].ticket) reuse = i;
        else if (oldest == VK_GSR2_SLOTS || guest_flow.slots[i].ticket < guest_flow.slots[oldest].ticket)
            oldest = i;
    }
    if (oldest == VK_GSR2_SLOTS) return reuse;
    typeof(guest_flow.slots[0]) *sample = &guest_flow.slots[oldest];
    uint64_t stamps[2];
    VkResult read = vkGetQueryPoolResults(V.dev, guest_flow.queries, 2 * oldest, 2,
        sizeof stamps, stamps, sizeof stamps[0], VK_QUERY_RESULT_64_BIT);
    if (read == VK_SUCCESS) {
        guest_flow.missing_timestamps = 0;
        uint64_t mask = V.timestamp_bits >= 64 ? UINT64_MAX :
                        (UINT64_C(1) << V.timestamp_bits) - 1;
        double ms = (double)((stamps[1] - stamps[0]) & mask) * V.props.limits.timestampPeriod / 1e6;
        dm_guest_flow_cost_record(&guest_flow.costs,sample->source_ticket,sample->generation,sample->budget_ms,ms);
    } else if (++guest_flow.missing_timestamps >= 3) {
        guest_flow.retry_after = dm_flow_resource_defer(&guest_flow.failures, ticket);
        dm_flow_budget_retire_samples(&guest_flow.policy);
        guest_flow.missing_timestamps = 0;
    }
    sample->ticket = 0;
    return oldest;
}

static VkDescriptorSet guest_flow_record(VkCommandBuffer cb, uint64_t stream) {
    const uint64_t ticket = g_tex_frame + 1;
    const VkExtent2D iw = g_guest_scene.extent, ow = {P_att[0].w, P_att[0].h};
    if (!V.timestamp_bits || guest_flow.pending || guest_flow.ticket == ticket ||
        iw.width < 16 || iw.height < 16 ||
        !dm_recon_extent_ok(ow.width, ow.height, V.props.limits.maxFramebufferWidth,
                                               V.props.limits.maxFramebufferHeight)) return VK_NULL_HANDLE;
    const uint64_t source_ticket=vk_replay_current_source();
    const uint64_t lifecycle_epoch=dm_front_lifecycle_epoch();
    if(!source_ticket||(lifecycle_epoch&1u))return VK_NULL_HANDLE;
    dm_fg_pressure_report pressure=vk_fg_pressure_snapshot();
    if(dm_flow_budget_block_critical(&guest_flow.policy,source_ticket,dm_recon_pressure_critical(&pressure))) {
        if (guest_flow_trim_critical(vk_fence_done()))
            guest_flow.feedback_since=source_ticket;
        return VK_NULL_HANDLE; // keep native/spatial draw; no optional temporal allocation
    }
    const uint64_t done = vk_fence_done();
    if (guest_flow.input.width != iw.width || guest_flow.input.height != iw.height ||
        guest_flow.output.width != ow.width || guest_flow.output.height != ow.height) {
        if (guest_flow.retire > done) return VK_NULL_HANDLE;
        guest_flow_drop();
        guest_flow.input = iw;
        guest_flow.output = ow;
        guest_flow.retry_after = guest_flow.failures = 0;
        ++guest_flow.epoch;
    }
    if (ticket < guest_flow.retry_after) return VK_NULL_HANDLE;
    if (!guest_flow.ctx) {
        VkDeviceSize heap = 0;
        for (uint32_t i = 0; i < V.mem.memoryHeapCount; ++i)
            if ((V.mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) &&
                V.mem.memoryHeaps[i].size > heap) heap = V.mem.memoryHeaps[i].size;
        guest_flow.ctx = vk_gsr2_create_replay(iw, ow, dm_recon_budget(heap));
        VkQueryPoolCreateInfo queries = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0,
            VK_QUERY_TYPE_TIMESTAMP, 2 * VK_GSR2_SLOTS};
        if (!guest_flow.ctx || !vk_gsr2_replay_bindings(guest_flow.ctx, guest_flow_layout()) ||
            vkCreateQueryPool(V.dev, &queries, NULL, &guest_flow.queries) != VK_SUCCESS) {
            guest_flow_drop();
            guest_flow.retry_after = dm_flow_resource_defer(&guest_flow.failures, ticket);
            return VK_NULL_HANDLE;
        }
    }
    extern int dm_opmode(void);
    const int docked = dm_opmode() != 0;
    const uint32_t surface = atomic_load_explicit(&guest_flow_surface_epoch, memory_order_relaxed);
    if (docked != guest_flow.docked || surface != guest_flow.surface_epoch) {
        guest_flow.surface_epoch = surface;
        guest_flow.docked = docked;
        ++guest_flow.epoch;
        dm_flow_budget_invalidate(&guest_flow.policy);
    }
    if(lifecycle_epoch!=guest_flow.lifecycle_epoch) {
        guest_flow.lifecycle_epoch=lifecycle_epoch;
        ++guest_flow.epoch;
        dm_flow_budget_source_reset(&guest_flow.policy,DM_RECON_SOURCE_PAUSE);
        guest_flow.feedback_since=source_ticket;
    }
    (void)dm_flow_feedback_read(&guest_flow_feedback,source_ticket,lifecycle_epoch,&guest_flow.feedback);
    // Unknown feedback must not reset the workload's measured cooldown by
    // replacing its cadence with zero. Retain the last valid cadence.
    dm_flow_feedback_cadence(&guest_flow.feedback,source_ticket,lifecycle_epoch,&guest_flow.feedback_cadence_us);
    const uint32_t period_us=guest_flow.feedback_cadence_us;
    const float budget_ms = period_us ? period_us * 0.0002f : 2.0f;
    dm_flow_workload workload = {.iw = iw.width, .ih = iw.height, .ow = ow.width, .oh = ow.height,
        .cadence_us = ((period_us + 500u) / 1000u) * 1000u,
        .source_format = VK_FORMAT_R8G8B8A8_UNORM, .output_format = VK_FORMAT_R16G16B16A16_SFLOAT};
    uint64_t generation=guest_flow.policy.generation;
    dm_flow_budget_set_workload(&guest_flow.policy,&workload);
    if(generation!=guest_flow.policy.generation)guest_flow.feedback_since=source_ticket;
    unsigned backlog;
    unsigned slot=guest_flow_slot(done,ticket,&backlog);
    uint64_t was_retry=guest_flow.policy.retry_after;
    dm_guest_flow_cost_observe(&guest_flow.costs,&guest_flow.policy,&guest_flow.feedback,
        source_ticket,lifecycle_epoch,vk_replay_source_ms);
    if(!was_retry&&guest_flow.policy.retry_after)
        guest_flow.policy.last_pressure=source_ticket; // older feedback predates this decision
    uint64_t evidence=dm_flow_feedback_apply(&guest_flow.policy,&guest_flow.feedback,source_ticket,
        lifecycle_epoch,guest_flow.feedback_since,backlog>=2);
    if(slot==VK_GSR2_SLOTS||backlog>=2||ticket<guest_flow.retry_after)return VK_NULL_HANDLE;
    // Cooldown recovery is gated by the newest actually observed source, not
    // the current replay counter. This may conservatively delay a probe by
    // up to eight real sources but never invents consecutive quiet samples.
    uint64_t decision=guest_flow.policy.retry_after?evidence:source_ticket;
    if(dm_flow_budget_recovery_due(&guest_flow.policy,decision)&&!vk_quality_recovery_try(4000))
        return VK_NULL_HANDLE;
    if(!dm_flow_budget_can_attempt(&guest_flow.policy,decision))return VK_NULL_HANDLE;
    dm_temporal_frame frame = {.ticket = ticket, .stream = stream, .epoch = guest_flow.epoch,
        .iw = iw.width, .ih = iw.height, .ow = ow.width, .oh = ow.height,
        .inputs = DM_TEMPORAL_IMAGE_PAIR, .variants = DM_TEMPORAL_2FS, .real = 1, .memory_ok = 1};
    vk_gsr2_output result;
    vk_gsr2_timing timing = {guest_flow.queries, 2 * slot};
    if (!vk_gsr2_record_replay(guest_flow.ctx, cb, slot, &frame, g_guest_scene.image,
                               &timing, &result)) return VK_NULL_HANDLE;
    guest_flow.slots[slot].ticket = ticket;
    guest_flow.slots[slot].source_ticket=source_ticket;
    guest_flow.slots[slot].generation = guest_flow.policy.generation;
    guest_flow.slots[slot].budget_ms = budget_ms;
    guest_flow.slot = slot;
    guest_flow.pending_budget_ticket=decision;
    guest_flow.ticket = ticket;
    guest_flow.pending = guest_flow.active = 1;
    return vk_gsr2_replay_sample(guest_flow.ctx, slot, &result);
}

static float rs_draw_scale(void) {
    return rs_scene_active && g_rs_pass_scaled ? g_rs_raster.scale : 1.0f;
}

// A split after descriptor collection can turn a scaled clear into a native
// LOAD or admit a previously native draw. Only the private raster's support
// binding changes. Keep prior draws and the set cache immutable and avoid
// walking guest descriptors again (that can queue new alias transfers).
static __attribute__((noinline)) int rs_rebind_fragment_scale(const vkshader_t *fs,VkDescriptorSet *set,float scale) {
    if ((unsigned)fs->nbind>96) return 0;
    const dmsv_bind *binding=NULL;
    for (int i=0;i<fs->nbind;i++) if (fs->b[i].kind==RK_SUPPORT) {
        if (binding || fs->b[i].desc!=RD_UBO || fs->b[i].count!=1 || fs->dyn[i]) return 0;
        binding=&fs->b[i];
    }
    if (!binding) return 1;
    VkDescriptorBufferInfo support;
    if (!vk_shader_resolution_support(fs,scale,NULL,0,&support)) return 0;
    VkDescriptorSet dst=vk_alloc_set(fs->dsl);
    if (!dst) return 0;
    VkWriteDescriptorSet write={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,dst,binding->binding,
        0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,NULL,&support,NULL};
    VkCopyDescriptorSet copies[96];
    uint32_t n=0;
    for (int i=0;i<fs->nbind;i++) {
        const dmsv_bind *b=&fs->b[i];
        if (b==binding) continue;
        // Same layout and array counts as shader_layout. Dynamic offsets
        // stay in the draw's original dofs array, ordered by binding.
        copies[n++]=(VkCopyDescriptorSet){VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,NULL,
            *set,b->binding,0,dst,b->binding,0,b->count?b->count:32};
    }
    vkUpdateDescriptorSets(V.dev,1,&write,n,copies);
    g_set_new++;
    *set=dst;
    return 1;
}

static int prepare_draw(int prim, int indexed, int temporal_draw) {
    g_guest_filter_bound = g_guest_sharpness_bound = 0;
    easu_timing.mark_draw=0;
    // DM_VK_CB_DRAWS (read every submission, default 128, 0 = never): the replay is cut every that many draws and what is recorded goes to the GPU at once
    // (vk_cmd_split), so the GPU works on the frame while the rest is replayed instead of after all of it: NEO's Scramble Crossing 36.7 → 15.7 ms a frame
    g_cb_draws++;   // the cut itself happens between passes (begin_pass); inside one only with DM_VK_PASS_SPLIT (below): a pass cut in two stores and reloads its attachments
    g_tracing = g_draw_i == g_bis_trace && g_bis_trace >= 0;
    // the change being tried applies to the found draw and every later one (the later draws are refused too: changing one draw alone proves nothing)
    int var = g_bis_trace >= 0 && g_draw_i >= g_bis_trace ? g_bis_var : 0; if (g_bis_var) g_tracing = 0;   // full logs only the first time
    g_var_now = 0;
    if (var == 6) vk_end_pass();   // a new pass for this draw
    // A program may have no fragment stage (a depth-only draw: NVN binds by stage mask, and Metroid Dread draws about nine a frame so in its intro; nvn_mtl.m makes them vertex-only pipelines):
    // drawn with no fragment shader and no colour written (Vulkan leaves colour outputs undefined without one), as before only rasterizer-discard draws were
    if (!S.sh[0]) { g_vkst.skip_prog++; VKRED_ONCE(50, "draw with a program whose shaders are not in the bundle: skipped"); return 0; }
    if (g_x_nogs && S.sh[2]) return 0;   // DM_VK_X_NOGS=1 (live, A/B): draws with a geometry shader are left out
    for (int i = 0; i < g_x_nskipvs; i++) if (S.sh[0]->key == g_x_skipvs[i]) return 0;   // DM_VK_X_SKIPVS=<key>[,<key>...] (live, up to 8): draws with these vertex shaders are left out
    // A run of draws with rasterizer discard gets a pass of its own: the pass ends where such a run begins and where it ends (and begin_pass puts a barrier
    // before the next). They are vertex shaders that write memory the later draws read: Xenoblade Chronicles 3 transforms its meshes with point draws
    // (724ddce6 then 37d04447, cf66cef4), which share passes with its G-buffer draws. NVN's GPU runs draws in order; Adreno, a tiled GPU, runs the vertex
    // shaders of a pass's draws in its binning pass, and draws read vertices not yet written: thin black slivers over the cliffs and grass in 17-20 of
    // 361 frames, 0 with this (0 also with the draws of 37d04447 and cf66cef4 left out). A pass for each such draw instead, splitting the runs, lost
    // Noah's hair (724ddce6's draws come in pairs in one pass); the run kept together draws it. About +1 ms of replay, +0.1 ms of GPU a frame, 33.2 ms
    // frames held. DM_VK_X_RDKEEP=1 (live, A/B): they stay in the pass
    // Where a run ends, the memory its shaders wrote is read by a transfer (rd_read): with barriers alone, the draws of the next passes still met vertices the
    // run had not written yet. Xenoblade Chronicles 3 sways its grass with point draws (5f6491f9 for its depth pre-pass, c0882609 for its G-buffer) whose records
    // the grass cards draw from, the G-buffer's with depth EQUAL against the pre-pass: whole blades failed the test and stayed black, a different few each frame
    // (the grass flicker, stable on the Switch). Grass blades the G-buffer never wrote: 900-2,300 a frame, 0 with this (8 dumps); flicker on screen 4.2-7.7
    // spiking blocks a frame, 0.0-0.5. Everything the two passes read matched (records over 60 frames, instances, index data, shader code: the G-buffer's
    // vertex shader drawing the pre-pass too changed nothing), and a full GPU wait after each submission, explicit barrier bits or a barrier to vertex input
    // did not help; drawing from a copy of the records did, as did a command buffer cut or a transfer read of the written buffer at either end of the run.
    // About +0.45 ms of GPU a frame, 33.2 ms frames held. DM_VK_RD_TOUCH=0 (live, A/B): no read
    { static int prev; static uint64_t wa[16]; static int nwa; int rd = S.rast_discard; if (!g_x_rdkeep && rd != prev && S.pass_open) vk_end_pass();
      if (rd) { if (!prev) nwa = 0; for (int r = 0; r < 16 && nwa < 16; r++) { uint64_t x = S.ssbo[0][r].addr; int have = 0; for (int i = 0; i < nwa; i++) have |= wa[i] == x; if (x && !have) wa[nwa++] = x; } }
      else if (prev && g_rd_touch && !S.pass_open) rd_read(wa, nwa);
      prev = rd; }
    // DM_VK_PASS_SPLIT=n (live, 0 = off): a pass is ended after every n of its draws and begun again on the same attachments (every load op LOAD: clears folded into
    // the first part's load ops are not run again), with a cut before it (begin_pass, g_psplit_now), so its first parts reach the GPU while the replay records the rest:
    // DM_VK_CB_DRAWS cuts only between passes, and Unicorn Overlord's battle map draws ~2,030 of its ~3,546 draws in one 1280x720 pass (13.3 ms of GPU, all after its
    // replay: the 15.5 ms GPU tail). Not inside a run of rasterizer discard (it stays in one pass, see above), and only a pass without depth: a pass that goes on with a
    // depth buffer begun in an earlier command buffer meets Adreno's stale LRZ (begin_pass). DM_VK_PASS_SPLIT_DEPTH=1 (live, A/B) splits those too, with begin_pass's
    // write-back of a depth texel (lrz_touch) before the second part. The pipeline, dynamic state, sets and buffers are bound again (vk_end_pass, g_cmd_gen); deferred
    // uniform updates stay deferred (the draws read their shadows), as at any cut. Only while vk_cmd_split can still begin a part: otherwise the pass would be cut for nothing
    if (g_psplit > 0 && g_x_cbdraws > 0 && S.pass_open == 1 && g_pass_draws >= (uint64_t)g_psplit && !S.rast_discard && (!S.daspect || g_psplit_depth)) {
        int vk_cmd_parts_left(void); if (vk_cmd_parts_left() > 0) { { static int n; if (n++ < 3) VKLOG("pass split: pass %d (%ux%u) after %llu draws, depth %d", g_sub_pass - 1, S.pass_w, S.pass_h, (unsigned long long)g_pass_draws, S.dfmt); }
            vk_end_pass(); g_psplit_now = 1; } }
    else if (g_psplit > 0 && S.pass_open == 1 && g_pass_draws == (uint64_t)g_psplit && S.daspect && !g_psplit_depth) { static int n; if (n++ < 3) VKLOG("pass split: pass %d (%ux%u) has depth (format %d): not split", g_sub_pass - 1, S.pass_w, S.pass_h, S.dfmt); }
    if (g_order_pending) { g_order_pending = 0; g_order_check = S.pass_open == 1; }   // an order-only barrier kept the pass open: decided below, once the draw's images are known
    int defer_pass = temporal_draw && S.pass_open != 1 && !g_order_check && !g_tracing &&
        !g_bis_on && g_bis_trace < 0 && !dbg_draw() && V.has_dynrender && V.timestamp_bits;
    if (!prepare_draw_pass(defer_pass)) { g_vkst.skip_rt++; return 0; }
    if (g_x_tracepass >= 0 && g_sub_pass - 1 == g_x_tracepass) g_tracing = 1;
    const int diag_timing = g_prof_on || vk_pass_dump_user_active();
    uint64_t t0 = diag_timing ? tick() : 0;
    VkCommandBuffer cb = vk_cmd();
    if (g_no_cull < 0) g_no_cull = getenv("DM_VK_NOCULL") != NULL;
    pkey k; memset(&k, 0, sizeof k);
    for (int i = 0; i < 3; i++) k.key[i] = S.sh[i] ? S.sh[i]->key : 0;
    k.debug_mode = vertex_debug_mode(k.key[0]);
    k.topo = topo(prim); k.restart = S.prim_restart && (k.topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || k.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || k.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) && indexed;
    if (g_front_ovr < -1) { const char *e = getenv("DM_VK_FRONT"); g_front_ovr = e ? (atoi(e) == 2 ? 2 : atoi(e) ? 1 : 0) : -1; }   // =2: the rule's answer inverted (a game that uses both windings)
    k.raster_discard = S.rast_discard; k.alt = (uint32_t)g_spv_alt; k.cull = g_no_cull ? 0 : S.poly.cull;
    // counter-clockwise front faces in Vulkan's framebuffer: Vulkan's clip space has y down, Metal's up (nvn_mtl.m: CCW when (front == CCW) != lower left), and the
    // lower-left origin mode flips the viewport again, so CCW when (front == CCW) == lower left. Taken as given, upper-left games (NEO) culled their ground and walls
    k.front = g_front_ovr == 0 || g_front_ovr == 1 ? (uint32_t)g_front_ovr : (((S.poly.front == NVN_FRONT_FACE_CCW) == (g_lower_left != 0)) != (g_flipy != 0)) ^ (g_front_ovr == 2);
    static int plog = -1; if (plog < 0) plog = getenv("DM_VK_PIPE_LOG") ? atoi(getenv("DM_VK_PIPE_LOG")) > 0 : 0;   // the polygon-state lines come with DM_VK_PIPE_LOG: unset costs one branch per draw
    if (plog) { static int n; if (n < 16) { static int seen[16]; int b = (S.poly.cull & 3) << 2 | (S.poly.front & 1) << 1 | (g_lower_left != 0); if (!seen[b]) { seen[b] = 1; n++;
        VKLOG("polygon state: cull %d, front %d, lower-left origin %d, flipy %d → Vulkan cull %u front %u (DM_VK_FRONT=%d, DM_VK_NOCULL=%d)",
              (int)S.poly.cull, (int)S.poly.front, g_lower_left != 0, g_flipy != 0, k.cull, k.front, g_front_ovr, g_no_cull); } } }
    k.mode = S.poly.mode; k.depth_clamp = S.depth_clamp;
    k.bias_en = (S.poly.offset_en & (S.poly.mode == 0 ? 1 : S.poly.mode == 1 ? 2 : 4)) != 0;
    if (var == 2) k.bias_en = 0;
    if (var == 8) k.raster_discard = 1;   // no fragment shader in the pipeline
    int has_depth = (S.daspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0, has_stencil = (S.daspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    if (has_depth && V.has_depth_bounds && S.bounds.enable) k.depth_clamp |= 2;
    k.dt = has_depth && S.ds.dt; k.dw = S.ds.dw; k.df = S.ds.df; k.st = has_stencil && S.ds.st;
    static int npl; if (g_x_logfs && S.sh[1] && S.sh[1]->key == g_x_logfs && npl++ < 60) VKLOG("logfs: present %llu pass %d (%ux%u, %llu draws before): depth attachment %d test %d (state %d) func %u write %u; depth range %.9g %.9g; viewport %.1f %.1f %.1f %.1f",
        (unsigned long long)g_tex_frame, g_sub_pass - 1, S.pass_w, S.pass_h, (unsigned long long)g_pass_draws, has_depth, k.dt, S.ds.dt, k.df, k.dw, S.dnear, S.dfar, S.vp[0][0], S.vp[0][1], S.vp[0][2], S.vp[0][3]);
    // A depth buffer that a fragment shader wrote through gl_FragDepth: Adreno's early culling (LRZ) then rejects whole triangles of later draws that test it, in some frames
    // and not others, with the same draws, state and depth contents. Hades II downsamples its scene depth into a 640x360 D24S8 with such a shader (Blit2DDepth), then
    // draws its lights into it with the depth test on and no depth write: the lights went out in turn every 24-48 frames (whole halves of light quads missing in pass dumps),
    // and Xenoblade Chronicles 3's cloud dome (its depth downsampled the same way) lost whole triangles. The light shader rewritten to write gl_FragDepth = gl_FragCoord.z
    // (the same depth, tested after the shader) brought the pulses to 0 in 5 recordings, against 8-21; neither writing the depth image back by transfer (one texel or the
    // whole image) nor waiting for the GPU after each submission changed them. So draws that test such a buffer (written in the last two presents) use that variant.
    // Not with a depth bias (gl_FragCoord.z need not carry it). DM_VK_FDZ=0 (live): never
    { vkimg_t *dim = has_depth ? P_att[8].im : NULL; vkshader_t *fsh = k.raster_discard ? NULL : S.sh[1];
      if (dim && fsh && fsh->depth_repl && k.dt && k.dw) dim->fdz_frame = g_tex_frame + 1;
      k.fdz = g_fdz && dim && fsh && !fsh->depth_repl && k.dt && !k.bias_en && dim->fdz_frame && g_tex_frame + 1 - dim->fdz_frame <= 2;
      // BOTW's half-size D16 resolve uses a separate depth producer from
      // the three sampled cascades. Keep the old global FDZ policy intact.
      if (V.driver_id==VK_DRIVER_ID_MESA_RADV && dim && fsh && vk_shadow_resolve_key(fsh->key)) {
          static int enabled=-1;
          if (enabled<0) { const char *env=getenv("DM_VK_RADV_SHADOW_LATE_DEPTH"); enabled=!env || atoi(env); }
          int late_shadow=vk_shadow_late_depth(enabled,1,fsh->key,dim->fmt==VK_FORMAT_D16_UNORM,
              dim->layers,dim->samples,k.dt,k.dw,k.bias_en,k.st,fsh->depth_repl,g_tex_frame+1,dim->fdz_frame);
          k.fdz |= late_shadow;
          static unsigned logged[2];
          if (logged[!!late_shadow]++<6) VKLOG("[shadow-depth] %s shader %016llx format %d %ux%u producer %llu frame %llu test %u write %u bias %u stencil %u",
              late_shadow?"late-depth selected":"native depth retained",(unsigned long long)fsh->key,
              dim->fmt,dim->w,dim->h,(unsigned long long)dim->fdz_frame,(unsigned long long)g_tex_frame+1,k.dt,k.dw,k.bias_en,k.st);
      } }
    k.sf[0] = S.ds.sf_f; k.sf[1] = S.ds.sf_b; k.sfail[0] = S.ds.fail_f; k.szfail[0] = S.ds.zfail_f; k.szpass[0] = S.ds.zpass_f; k.sfail[1] = S.ds.fail_b; k.szfail[1] = S.ds.zfail_b; k.szpass[1] = S.ds.zpass_b;
    // vertex input: every location the vertex shader reads
    vkshader_t *vsh = S.sh[0]; uint32_t in_mask = vsh ? vsh->local[0] : 0, int_mask = vsh ? vsh->local[1] | vsh->local[2] : 0, sint_mask = vsh ? vsh->local[1] : 0;
    uint32_t used_streams = 0; int need_zero = 0;
    { static int vl_read, done; static uint64_t vl_key;   // DM_VK_VATTR_LOG=<vertex shader key>: once, the vertex inputs the draw really has. Read once (start-up): one branch per draw when unset
      if (!vl_read) { const char *vl = getenv("DM_VK_VATTR_LOG"); vl_key = vl && *vl ? strtoull(vl, NULL, 16) : 0; vl_read = 1; }
      if (vl_key && !done && S.sh[0] && S.sh[0]->key == vl_key) { done = 1;
          VKLOG("vattr: VS %016llx reads locations %#x", (unsigned long long)S.sh[0]->key, in_mask);
          for (int loc = 0; loc < 16; loc++) { if (!(in_mask >> loc & 1)) continue; va_st a; memcpy(&a, &S.vattr[loc], 4);
              VKLOG("vattr: loc %d fmt %#x stream %d offset %u | stream stride %u divisor %u | buffer %p", loc, a.fmt, a.stream, a.offset,
                    a.stream < 16 ? S.vstream[a.stream].stride : 0, a.stream < 16 ? S.vstream[a.stream].divisor : 0,
                    (void *)(uintptr_t)(a.stream < 16 ? S.vbuf[a.stream].address : 0)); } } }
    for (int loc = 0; loc < 16; loc++) {
        if (!(in_mask >> loc & 1)) continue;
        va_st a; memcpy(&a, &S.vattr[loc], 4);
        VkFormat f = a.fmt ? vertex_format(a.fmt, int_mask >> loc & 1, sint_mask >> loc & 1) : VK_FORMAT_UNDEFINED;
        if (f == VK_FORMAT_UNDEFINED || a.stream >= 16 || !S.vbuf[a.stream].address) { k.attr[k.nattr++] = (typeof(k.attr[0])){(uint32_t)loc, 16, int_mask >> loc & 1 ? (sint_mask >> loc & 1 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT) : VK_FORMAT_R32G32B32A32_SFLOAT, a.fmt ? 16u : 0u}; need_zero = 1; continue; }   // disabled format: (0,0,0,1); invalid/unbacked enabled input: zero fallback in the next 16 bytes
        k.attr[k.nattr++] = (typeof(k.attr[0])){(uint32_t)loc, a.stream, f, a.offset};
        used_streams |= 1u << a.stream;
    }
    for (int s = 0; s < 16; s++) if (used_streams >> s & 1) k.bind[k.nbind++] = (typeof(k.bind[0])){(uint32_t)s, S.vstream[s].stride, S.vstream[s].divisor ? 1u : 0u, S.vstream[s].divisor};
    if (need_zero) k.bind[k.nbind++] = (typeof(k.bind[0])){16, 0, 0, 0};
    // attachments and blending
    k.ncol = (uint32_t)S.ncol; k.dfmt = S.dfmt; k.samples = S.samples ? S.samples : 1; k.a2c = S.ms.a2c;
    k.logic_en = S.color.logic_op != 3 && S.color.logic_op != 0 && 0;   // logic ops: not on mobile render targets in version 1
    k.logic_op = S.color.logic_op;
    uint32_t outputs = S.sh[1] ? ((k.debug_mode & 1) ? 0xffu : S.sh[1]->out_locs) : 0;
    for (int i = 0; i < S.ncol; i++) {
        k.cfmt[i] = S.cfmt[i];
        k.wmask[i] = S.cfmt[i] && S.sh[1] ? (S.chmask.mask >> (4 * i)) & 0xf : 0;   // no fragment shader: no colour written
        // Upstream seedds/nxnative 742318ae color_operations: Maxwell leaves
        // absent outputs untouched, as nvn_mtl.m does for Metal colour attachments.
        if (!(outputs & (1u << i))) { k.wmask[i] = 0; continue; }
        // Blend eligibility follows the actual attachment view, not its storage format.
        if (((S.color.blend_en >> i) & 1) && k.cfmt[i] && !fragment_attachment_class(k.cfmt[i])) {
            k.blend_en |= 1u << i;
            k.bl[i].src = S.blend[i].src_rgb; k.bl[i].dst = S.blend[i].dst_rgb; k.bl[i].srca = S.blend[i].src_a; k.bl[i].dsta = S.blend[i].dst_a; k.bl[i].eq = S.blend[i].eq_rgb; k.bl[i].eqa = S.blend[i].eq_a;
            // MIN/MAX consume the unweighted components, not the factors.
            // Canonicalize before dual-source selection, independently for RGB/alpha.
            if (k.bl[i].eq == 4 || k.bl[i].eq == 5) k.bl[i].src = k.bl[i].dst = 2;
            if (k.bl[i].eqa == 4 || k.bl[i].eqa == 5) k.bl[i].srca = k.bl[i].dsta = 2;
        }
    }
    if (S.ncol > 1 && P_att[0].im == &g_s0_image) { k.wmask[0] = 0; k.blend_en &= ~1u; }   // slot 0's scratch (DM_VK_SLOT0_FILL): nothing written there
    // Dual-source blending: NVN blends colour target 0 with the shader's output 1 as its second source (factors SRC1_*, 0x10-0x13), the translator declares that output at
    // location 1, and Vulkan takes the second source only from location 0, index 1 (with location 1 the blend reads undefined values: Pokémon Legends: Arceus's post effects,
    // shader ha_post_effects variation 4, washed the whole picture out; the validation layer named it). Such a pipeline takes the fragment shader's dual-source variant
    #define SRC1F(x) ((x) >= 0x10 && (x) <= 0x13)
    k.dual = (k.blend_en & 1) && S.sh[1] && !k.raster_discard && (SRC1F(k.bl[0].src) || SRC1F(k.bl[0].dst) || SRC1F(k.bl[0].srca) || SRC1F(k.bl[0].dsta));
    #undef SRC1F
    k.clip_neg1 = dm_position_key(S.vp_sw[0],!g_depth_zero);
    // layout and pipeline
    VkDescriptorSetLayout dsl[5] = {0}; int nsets = 0;
    for (int st = 0; st < 3; st++) if (S.sh[st] && !(st == 1 && k.raster_discard)) { dsl[S.sh[st]->set] = S.sh[st]->dsl; if (S.sh[st]->set + 1 > nsets) nsets = S.sh[st]->set + 1; }
    // the last draw's set layouts and what vk_pipeline_layout made of them (it fills absent stages with the empty layout): its lock and hash took ~10% of the
    // replay thread on Unicorn Overlord's battle map. Pipeline layouts are never destroyed
    static VkDescriptorSetLayout l_in[5], l_out[5]; static int l_n = -1; static VkPipelineLayout l_lay; VkPipelineLayout layout;
    if (nsets == l_n && !memcmp(dsl, l_in, sizeof l_in)) { memcpy(dsl, l_out, sizeof l_out); layout = l_lay; }
    else { memcpy(l_in, dsl, sizeof l_in); l_n = nsets; layout = l_lay = vk_pipeline_layout(dsl, nsets); memcpy(l_out, dsl, sizeof l_out); }
    // descriptor sets first: the views they are given decide which shader variants the pipeline takes (integer texels, vk_shader_module)
    g_var_now = var;
    VkDescriptorSet sets[5] = {0};
    uint32_t dofs[5][96], ndofs = 0, dall[3 * 96];
    uint64_t t1d = diag_timing ? tick() : 0;
    g_guest_source_ok = g_guest_sampler_caps = g_guest_uniform_ok = 0;
    g_guest_scene.image = VK_NULL_HANDLE;
    g_guest_sample_view=VK_NULL_HANDLE;
    int guest_mode = S.sh[1] && S.sh[1]->guest_filter_certified ? dm_spatial_mode() : SP_NATIVE;
    g_guest_filter_check = guest_mode != SP_NATIVE && spatial_mode_valid(guest_mode) &&
        nsets == 2 && !vk_rs_cache_has_scaled() &&
        k.ncol == 1 && k.cfmt[0] == VK_FORMAT_R8G8B8A8_UNORM && k.wmask[0] == 15 &&
        !k.dfmt && !k.blend_en && !k.logic_en && !k.raster_discard && !k.a2c &&
        k.samples == 1 && !k.alt && !k.debug_mode && !k.key[2] && !vsh->xfb && !shader_wmem(vsh);
    g_input_descriptor_count = 0;
    g_input_collect_descriptors = indexed && g_input_capture && g_input_vs &&
        g_pd_state == 1 && g_pd_full && input_capture_matches(k.key[0], k.key[1]);
    for (int st = 0; st < 3; st++) if (S.sh[st] && !(st == 1 && k.raster_discard)) {
        uint64_t m0 = g_set_memo; int n0 = g_stn[st]; g_stn[st] = 0; g_coll_st = st;   // the images it is collected with (vk_watch); a memoized set keeps the last ones
        sets[S.sh[st]->set] = stage_set(st, S.sh[st], dofs[S.sh[st]->set], NULL); k.um[st] = g_num_um; k.im[st] = g_num_im; k.r32[st] = g_num_r32;
        g_coll_st = -1; if (g_set_memo != m0) g_stn[st] = n0;
        if (!sets[S.sh[st]->set]) { g_input_collect_descriptors = g_guest_filter_check = 0; g_vkst.skip_rt++; return 0; } }
    const char *guest_rejection = NULL;
    const int trace_guest = S.sh[1] && (g_x_logfs == S.sh[1]->key || S.sh[1]->guest_filter_certified);
    int guest_proven = g_guest_filter_check && g_guest_source_ok && g_guest_uniform_ok;
    int guest_temporal = guest_proven && guest_mode==SP_SGSR2 &&
        (g_guest_sampler_caps&SP_GUEST_COLOR_SAMPLE) && g_guest_scene.image &&
        defer_pass && S.pass_open==2 && P_ri.layerCount==1 &&
        P_ca[0].storeOp==VK_ATTACHMENT_STORE_OP_STORE;
    int guest_admitted = guest_proven && g_guest_sample_view &&
        (g_guest_sampler_caps&SP_GUEST_COLOR_SAMPLE);
    if (trace_guest && !guest_admitted && !guest_temporal) {
        if (!S.sh[1]->guest_filter_certified) guest_rejection = "fragment certificate";
        else if (guest_mode != SP_NATIVE) {
            if (!g_guest_filter_check) guest_rejection = "pipeline or attachment state";
            else if (!g_guest_source_ok) guest_rejection = "current source proof or view";
            else if (!(g_guest_sampler_caps&SP_GUEST_COLOR_SAMPLE)) guest_rejection = "ordinary color sampler";
            else if (!g_guest_uniform_ok) guest_rejection = "fragment uniform binding";
        }
    }
    g_input_collect_descriptors = g_guest_filter_check = 0;
    int alias_pending = vk_tex_bc_alias_pending();
    if (alias_pending || g_order_check) {
        float descriptor_scale = rs_draw_scale();
        vkshader_t *fs = k.raster_discard ? NULL : S.sh[1];
        if (alias_pending) {
            guest_admitted = guest_temporal = 0;
            guest_rejection = "compressed alias synchronization";
            vk_end_pass();
            if (!vk_tex_bc_alias_flush(vk_cmd())) {
                // A memo hit must not bypass re-registration on retry. Do not
                // invalidate the actual cached views or latch unrelated draws.
                for (unsigned i=0;i<3;++i) g_smemo[i].s=NULL;
                g_vkst.skip_rt++; return 0;
            }
            if (!begin_draw_pass()) { g_vkst.skip_rt++; return 0; }
            cb = vk_cmd();
        }
        if (g_order_check) {   // the order-only barrier before this draw (see g_order_keep)
            g_order_check = 0;
            if (g_pass_wmem || shader_wmem(S.sh[0]) || shader_wmem(fs) || shader_wmem(S.sh[2]) || order_feedback(3)) {
                // Descriptors were proven against the old pass. A harmless
                // order-only barrier can keep them; a pass split must fall back.
                if (guest_admitted || guest_temporal) guest_rejection = "attachment ordering split the pass";
                guest_admitted = guest_temporal = 0;
                g_order_ended++; vk_end_pass(); vk_img_barrier_all(vk_cmd());
                if (!begin_draw_pass()) { g_vkst.skip_rt++; return 0; }
                cb = vk_cmd();
            } else g_order_kept++;
        }
        float scale = rs_draw_scale();
        if (fs && scale!=descriptor_scale && !rs_rebind_fragment_scale(fs,&sets[fs->set],scale)) {
            g_vkst.skip_rt++; return 0;
        }
    }
    if (guest_admitted) k.guest_filter = spatial_guest_replay_mode(guest_mode,g_guest_sampler_caps,0);
    uint64_t tdesc = diag_timing ? tick() - t1d : 0; if (diag_timing) g_vkst.ns_desc += tdesc; if (g_prof_on) g_prof_ns[5] += tdesc;
    if (g_tracing) {
        VKLOG("  pipeline: topology %u restart %u discard %u cull %u front %u mode %u clamp %u bias %u; depth test %u write %u func %u stencil %u; attributes %u bindings %u; colour %u (format %u) samples %u a2c %u; blend enable %#x logic %u/%u; fragment depth variant %u (depth written by a shader at present %llu, now %llu)",
              k.topo, k.restart, k.raster_discard, k.cull, k.front, k.mode, k.depth_clamp, k.bias_en, k.dt, k.dw, k.df, k.st, k.nattr, k.nbind, k.ncol, k.cfmt[0], k.samples, k.a2c, k.blend_en, k.logic_en, k.logic_op,
              k.fdz, has_depth && P_att[8].im ? (unsigned long long)P_att[8].im->fdz_frame : 0ull, (unsigned long long)g_tex_frame + 1);
        if (k.st) VKLOG("  stencil: func %u/%u fail %u/%u zfail %u/%u pass %u/%u; compare mask %#x/%#x write mask %#x/%#x reference %#x/%#x", k.sf[0], k.sf[1], k.sfail[0], k.sfail[1], k.szfail[0], k.szfail[1], k.szpass[0], k.szpass[1],
                        (unsigned)S.smask[0], (unsigned)S.smask[1], (unsigned)S.swmask[0], (unsigned)S.swmask[1], (unsigned)S.sref[0], (unsigned)S.sref[1]);
        for (uint32_t i = 0; i < k.ncol; i++) VKLOG("  blend %u: src %#x dst %#x eq %u, alpha src %#x dst %#x eq %u, write mask %#x", i, k.bl[i].src, k.bl[i].dst, k.bl[i].eq, k.bl[i].srca, k.bl[i].dsta, k.bl[i].eqa, k.wmask[i]);
        for (uint32_t i = 0; i < k.nattr; i++) VKLOG("  attribute location %u binding %u format %u offset %u", k.attr[i].loc, k.attr[i].binding, k.attr[i].fmt, k.attr[i].off);
        for (uint32_t i = 0; i < k.nbind; i++) VKLOG("  binding %u stride %u rate %u divisor %u", k.bind[i].binding, k.bind[i].stride, k.bind[i].rate, k.bind[i].divisor);
    }
    // Canonicalize before every demand/async path; prewarm uses the same key.
    vk_pkey_normalize(&k, V.has_independent_blend);
    crumb_draw(k.key[0], k.key[1], k.key[2]);
    VkDescriptorSet temporal_set = VK_NULL_HANDLE;
    VkPipelineLayout guest_layout = VK_NULL_HANDLE;
    VkPipeline p = VK_NULL_HANDLE;
    if (guest_temporal) {
        k.guest_filter = spatial_guest_replay_mode(guest_mode,g_guest_sampler_caps,1);
        guest_layout = guest_spatial_layout(dsl, 1);
        p = guest_layout ? graphics_pipeline(&k, guest_layout) : VK_NULL_HANDLE;
        if (p) temporal_set = guest_flow_record(cb, k.key[0] ^ k.key[1]);
        if (!temporal_set) {
            p = VK_NULL_HANDLE;
            k.guest_filter = guest_admitted ?
                spatial_guest_replay_mode(guest_mode,g_guest_sampler_caps,0) : SP_NATIVE;
            if (!k.guest_filter) guest_rejection = "temporal unavailable; native fallback";
        }
    }
    if (!p && k.guest_filter==SP_FSR1 && defer_pass && guest_staged_admit() && guest_staged_choose(cb,&k)) {
        k.guest_filter=SP_GUEST_STAGED_FSR;
        guest_layout=guest_spatial_layout(dsl,2);
        p=guest_layout?graphics_pipeline(&k,guest_layout):VK_NULL_HANDLE;
        if (p) temporal_set=guest_staged_record(cb);
        if (!temporal_set) {
            p=VK_NULL_HANDLE;
            k.guest_filter=SP_FSR1;
        }
    }
    if (!p) {
        if (k.guest_filter > SP_BILINEAR) {
            guest_layout=guest_spatial_layout(dsl,1);
            temporal_set=guest_layout?guest_grid_set(g_guest_sample_view):VK_NULL_HANDLE;
            if (!temporal_set) {
                guest_rejection="independent spatial sampler unavailable";
                k.guest_filter=SP_NATIVE;
            }
        }
        if (k.guest_filter<=SP_BILINEAR) guest_layout=layout;
        p=guest_layout?graphics_pipeline(&k,guest_layout):VK_NULL_HANDLE;
    }
    if (!pass_commit()) { g_vkst.skip_rt++; return 0; }
    g_pass_wmem |= shader_wmem(S.sh[0]) | shader_wmem(k.raster_discard ? NULL : S.sh[1]) | shader_wmem(S.sh[2]);
    if (!p && k.guest_filter) {
        guest_rejection = "replacement pipeline unavailable";
        k.guest_filter = SP_NATIVE;
        temporal_set=VK_NULL_HANDLE;
        p = graphics_pipeline(&k, layout);
    } else if (p) layout = guest_layout;
    if (guest_rejection) {
        static uint64_t last_key, last_frame;
        static const char *last_reason;
        if (last_key != k.key[1] || last_reason != guest_rejection || g_tex_frame - last_frame >= 600) {
            VKLOG("[upscale] guest fragment %016llx at frame %llu, %ux%u: kept original draw (%s)",
                  (unsigned long long)k.key[1], (unsigned long long)g_tex_frame + 1,
                  P_att[0].w, P_att[0].h, guest_rejection);
            last_key = k.key[1]; last_reason = guest_rejection; last_frame = g_tex_frame;
        }
    }
    if (diag_timing) g_vkst.ns_pipe += tick() - t0 - tdesc;
    if (!p) { g_vkst.skip_pipe++; return 0; }
    g_guest_filter_bound = spatial_guest_report_mode(k.guest_filter);
    if (easu_timing.mark_draw && k.guest_filter!=(easu_timing.mode==DM_EASU_STAGED?SP_GUEST_STAGED_FSR:SP_FSR1))
        easu_timing.mark_draw=0;
    // A per-pass trace of the *actual* Vulkan raster/depth pipeline state.
    // Read only for an explicitly armed one-shot capture; at most three
    // samples from each depth-using pass and 72 lines per submission. The
    // trace never changes the draw, pipeline or depth attachment.
    if (g_pd_state == 1 && (S.daspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {
        const char *dt = getenv("DM_VK_PASSDUMP_DEPTH_STATE");
        if (dt && atoi(dt)) {
            static uint64_t last_epoch = UINT64_MAX;
            static unsigned written;
            if (last_epoch != g_set_epoch) { last_epoch = g_set_epoch; written = 0; }
            if (g_pass_draws <= 3 && written < 72) {
                ++written;
                VKLOG("[depthtrace] present %llu sub %llu pass %d draw %llu VS=%016llx FS=%016llx colors=%u depthfmt=%u test=%u write=%u compare=%u stencil=%u cull=%u front=%u discard=%u clipNeg1=%u depthRange=(%.7g,%.7g) viewport=(%.1f,%.1f,%.1f,%.1f) scissor=(%d,%d,%u,%u)",
                      (unsigned long long)g_tex_frame, (unsigned long long)g_set_epoch,
                      g_sub_pass - 1, (unsigned long long)g_pass_draws,
                      (unsigned long long)k.key[0], (unsigned long long)k.key[1],
                      k.ncol, k.dfmt, k.dt, k.dw, k.df, k.st, k.cull,
                      k.front, k.raster_discard, k.clip_neg1&1u, S.dnear, S.dfar,
                      S.vp[0][0], S.vp[0][1], S.vp[0][2], S.vp[0][3],
                      S.sc.x, S.sc.y, (unsigned)S.sc.w, (unsigned)S.sc.h);
            }
        }
    }
    texbind(&k);
    // Full diagnostics only: associate pipeline state with the observed draw
    // ordinal. This is evidence, not admission to a replacement path.
    uint64_t lighting = g_pd_state==1 && g_pd_full && !g_sc.metadata_only &&
        !k.raster_discard ? vk_pd_lighting(k.key[1]) : 0;
    // The HDR downsample shaders are reused for bloom and small UI images.
    if (lighting >= (UINT64_C(1)<<24) && (!(g_pd_light_done & 0xffffffu) ||
        S.pass_w<320 || S.pass_h<180 || k.cfmt[0]!=VK_FORMAT_B10G11R11_UFLOAT_PACK32))
        lighting=0;
    if (lighting) g_pass_light |= lighting;
    if (g_sc.usage && g_sc.rows < SC_ROWS && ((S.ncol == 1 && !S.daspect) || lighting)) {
        surface_binding_t b = surface_binding(NULL, VK_NULL_HANDLE, VK_FORMAT_UNDEFINED,
            (VkImageSubresourceRange){0}, -1, 1, k.key[1]);
        if (S.pass_open == 2) b.pass++;
        b.w = S.pass_w; b.h = S.pass_h; b.samples = k.samples;
        b.render_x = P_ri.renderArea.offset.x; b.render_y = P_ri.renderArea.offset.y;
        char state[1024];
        snprintf(state, sizeof state,
            "VS=%016llx;GS=%016llx;topology=%u;indexed=%d;blend=%u;write_mask=%u;depth_test=%u;depth_write=%u;stencil=%u;discard=%u;cull=%u;guest_viewport=%.9g,%.9g,%.9g,%.9g;guest_scissor=%d,%d,%u,%u;pass_draws_before=%llu;blend_rgb=%u,%u,%u;blend_alpha=%u,%u,%u;blend_constant=%.9g,%.9g,%.9g,%.9g;logic=%u,%u;a2c=%u;dual=%u;target_format=%u;outputs=%x;mrt_masks=%x;lighting=%llx",
            (unsigned long long)k.key[0], (unsigned long long)k.key[2],
            (unsigned)k.topo, !!indexed, (unsigned)k.blend_en, (unsigned)k.wmask[0],
            (unsigned)k.dt, (unsigned)k.dw, (unsigned)k.st, (unsigned)k.raster_discard, (unsigned)k.cull,
            S.vp[0][0], S.vp[0][1], S.vp[0][2], S.vp[0][3],
            S.sc.x, S.sc.y, (unsigned)S.sc.w, (unsigned)S.sc.h, (unsigned long long)g_pass_draws,
            k.bl[0].src, k.bl[0].dst, k.bl[0].eq, k.bl[0].srca, k.bl[0].dsta, k.bl[0].eqa,
            S.blendc[0], S.blendc[1], S.blendc[2], S.blendc[3], k.logic_en, k.logic_op, k.a2c, k.dual, k.cfmt[0],
            S.sh[1] ? (unsigned)S.sh[1]->out_locs : 0u, (unsigned)S.chmask.mask, (unsigned long long)lighting);
        surface_usage("draw-state", &b, -1, -1, NULL, state);
    }
    if (g_ubolog_key && g_ubolog_n > 0 && S.sh[0] && S.sh[0]->key == g_ubolog_key) {   // DM_VK_UBO_LOG: the pipeline the draw got, and its key's hash
        uint64_t kh = fnv(1469598103934665603ull, &k, sizeof k); VKLOG("ubo: present %llu pipeline %p key %016llx um %llx/%llx im %llx/%llx", (unsigned long long)g_tex_frame, (void *)p, (unsigned long long)kh,
              (unsigned long long)k.um[0], (unsigned long long)k.um[1], (unsigned long long)k.im[0], (unsigned long long)k.im[1]); }
    if (g_pd_state == 1 && g_pd_full && !g_sc.metadata_only && k.ncol == 1 &&
        (k.blend_en & 1u) && k.wmask[0] && !k.raster_discard) ++g_pass_blended_draws;
    g_vkst.draws++; if (++g_pass_draws > g_vkst.max_pass_draws) g_vkst.max_pass_draws = g_pass_draws;
    if (p != S.bound_pipe) { uint64_t tb = g_prof_on ? tick() : 0; vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); S.bound_pipe = p; if (g_prof_on) g_prof_ns[4] += tick() - tb; }
    set_dynamic(cb, (k.depth_clamp & 2) != 0);
    if (var == 1) { vkCmdSetDepthBias(cb, 0, 0, 0); memset(&g_bc.po, 0xff, sizeof g_bc.po); }
    uint32_t at[6] = {0};   // where each set's dynamic offsets start in dall
    for (int i = 0; i < nsets; i++) { at[i] = ndofs; for (int st = 0; st < 3; st++)   // the dynamic offsets: by set, then binding
        if (S.sh[st] && !(st == 1 && k.raster_discard) && S.sh[st]->set == i) { memcpy(dall + ndofs, dofs[i], sizeof(uint32_t) * (size_t)S.sh[st]->ndyn); ndofs += (uint32_t)S.sh[st]->ndyn; } }
    at[nsets] = ndofs;
    for (int i = 0; i < nsets; i++) if (!sets[i]) sets[i] = vk_alloc_set(dsl[i]);   // an absent stage's set: from the empty layout vk_pipeline_layout filled in
    // DM_VK_SETSPLIT=1 (live): under the same layout, only the run of sets whose handle or dynamic offsets changed is bound again. Adreno's vkCmdBindDescriptorSets
    // took ~22% of the replay thread on Unicorn Overlord's battle map (one load in it), and a draw that moves only its vertex stage's offsets sent the fragment set too
    if (!(dbg_draw() & 4) && g_setsplit && !bc_fresh() && g_bc.lay == layout && g_bc.nsets == (uint32_t)nsets && g_bc.ndofs == ndofs) {
        int lo = -1, hi = -1;
        for (int i = 0; i < nsets; i++) if (g_bc.sets[i] != sets[i] || memcmp(g_bc.dofs + at[i], dall + at[i], sizeof *dall * (at[i + 1] - at[i]))) { if (lo < 0) lo = i; hi = i; }
        if (lo >= 0) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, (uint32_t)lo, (uint32_t)(hi - lo + 1), sets + lo, at[hi + 1] - at[lo], dall + at[lo]);
            memcpy(g_bc.sets + lo, sets + lo, sizeof *sets * (size_t)(hi - lo + 1)); memcpy(g_bc.dofs + at[lo], dall + at[lo], sizeof *dall * (at[hi + 1] - at[lo])); } }
    else if (!(dbg_draw() & 4)) { int fresh = bc_fresh();
        if (fresh || g_bc.lay != layout || g_bc.nsets != (uint32_t)nsets || g_bc.ndofs != ndofs || memcmp(g_bc.sets, sets, sizeof *sets * (size_t)nsets) || memcmp(g_bc.dofs, dall, sizeof *dall * ndofs)) {
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, (uint32_t)nsets, sets, ndofs, dall);
            g_bc.lay = layout; g_bc.nsets = (uint32_t)nsets; g_bc.ndofs = ndofs; memcpy(g_bc.sets, sets, sizeof *sets * (size_t)nsets); memcpy(g_bc.dofs, dall, sizeof *dall * ndofs); } }
    if (temporal_set)
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 2, 1,
                                &temporal_set, 0, NULL);
    // vertex buffers: only group consecutive changed bindings (nx2android #803).
    VkBuffer vb_run[17];
    VkDeviceSize vo_run[17];
    uint32_t vb_first=0, vb_count=0;
    for (uint32_t i = 0; i < k.nbind; i++) {
        uint32_t b = k.bind[i].binding; VkBuffer buf; VkDeviceSize off;
        if (b == 16) { buf = vk_default_attribute_buffer(); off = 0; }
        else {
            buf = primitive_buffer(S.vbuf[b].address, S.vbuf[b].size, &off, 2);
            if (!buf) { buf = vk_zero_buffer(); off = 0; VKRED_ONCE(51, "vertex buffer outside the memory pools"); }
        }
        if (g_var_now == 5) { buf = vk_zero_buffer(); off = 0; }
        if ((dbg_draw() & 2) || b >= 17) continue;
        if (!bc_fresh() && g_bc.vb[b] == buf && g_bc.vo[b] == off) continue;
        if (vb_count && (!g_vb_coalesce || b != vb_first + vb_count)) {
            vkCmdBindVertexBuffers(cb, vb_first, vb_count, vb_run, vo_run);
            vb_count=0;
        }
        if (!vb_count) vb_first=b;
        vb_run[vb_count]=g_bc.vb[b]=buf;
        vo_run[vb_count++]=g_bc.vo[b]=off;
    }
    if (vb_count) vkCmdBindVertexBuffers(cb, vb_first, vb_count, vb_run, vo_run);
    if (k.guest_filter > SP_BILINEAR) {
        float sharpness = dm_recon_sharpness(dm_fsr_sharpness());
        int guest_rcas = k.guest_filter == SP_FSR1 || k.guest_filter == SP_SGSR2 || k.guest_filter == SP_GUEST_STAGED_FSR;
        g_guest_sharpness_bound = guest_rcas ? (int)(sharpness * 100.0f + 0.5f) : 0;
        // Keep GSR1's intrinsic edge filter at its historical default.
        float constants[] = {(float)P_att[0].w, (float)P_att[0].h,
            k.guest_filter == SP_SGSR1 ? 0.5f : sharpness};
        vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof constants, constants);
    }
    if (g_input_capture && g_pd_state == 1 && indexed &&
        input_capture_matches(k.key[0], k.key[1])) g_input_key = k;
    g_draw_color_candidates = color_draw_candidates(k.wmask, k.ncol, k.raster_discard);
    g_draw_ds_candidates = k.raster_discard ? 0 :
        ((k.dt && k.dw ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
         (k.st && !stencil_read_only() ? VK_IMAGE_ASPECT_STENCIL_BIT : 0));
    return 1;
}
// quads without an index buffer: one buffer of 0 1 2 0 2 3, 4 5 6 4 6 7, ... for up to QUAD_MAX quads (more are drawn as the first QUAD_MAX)
#define QUAD_MAX 65536u
static VkBuffer quad_index_buffer(uint32_t *nq) {
    static VkBuffer b; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (*nq > QUAD_MAX) { VKRED_ONCE(58, "quad draw of %u quads: the first %u drawn", *nq, QUAD_MAX); *nq = QUAD_MAX; }
    pthread_mutex_lock(&mu);
    if (!b) {
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, QUAD_MAX * 6 * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &b)); VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        VkDeviceMemory m; VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, b, m, 0));
        uint32_t *p; VKCHK(vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, (void **)&p));
        static const uint32_t pat[6] = {0, 1, 2, 0, 2, 3};
        for (uint32_t q = 0; q < QUAD_MAX; q++) for (int k = 0; k < 6; k++) p[q * 6 + k] = q * 4 + pat[k];
    }
    pthread_mutex_unlock(&mu);
    return b;
}
// quads: a triangle list of indices made on the CPU (from the game's index buffer for indexed draws)
static int quad_indices(uint32_t count, const uint8_t *src, int itype, int32_t first, VkBuffer *buf, VkDeviceSize *off) {
    uint32_t nq = count / 4; if (!nq) return 0;
    uint32_t *d = vk_scratch((VkDeviceSize)nq * 6 * 4, 4, buf, off);
    for (uint32_t q = 0; q < nq; q++) for (int k = 0; k < 6; k++) {
        static const int pat[6] = {0, 1, 2, 0, 2, 3}; uint32_t i = q * 4 + (uint32_t)pat[k];
        d[q * 6 + k] = !src ? (uint32_t)first + i : itype == 0 ? src[i] : itype == 1 ? ((const uint16_t *)src)[i] : ((const uint32_t *)src)[i];
    }
    return (int)(nq * 6);
}
// ---------------- transform feedback ----------------
// NVN's capture state (OP_TF_BIND / OP_TF_STATE). Each capturing draw (feedback on, a vertex shader translated with Xfb: shader_vk.py xfb_layout) is a Vulkan capture of its own:
// the buffers bound at the bytes written so far, Begin, the draw, End. So no pipeline is bound and no pass ends while a capture is active, and no counter buffer is read back:
// the host counts the bytes, as nvn_mtl.m tf_draw does (vertices the primitives emit × the buffer's stride). Xenoblade Chronicles 3 steps its GPU particles this way (8 shaders,
// up to 9 outputs interleaved in one buffer); before, those draws wrote nothing and the particles kept stale or zero state
static uint32_t xfb_verts(int prim, uint32_t n) {   // vertices a capture writes for n vertices of this primitive (strips and fans are written as lists)
    switch (topo(prim)) {
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: return n & ~1u;
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: return n >= 2 ? (n - 1) * 2 : 0;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST: return n / 3 * 3;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN: return n >= 3 ? (n - 2) * 3 : 0;
    default: return n;
    }
}
// A geometry shader's capture (Xenoblade Chronicles 3's particle update, 293ecebc0136519b: what it emits, 172 bytes a particle) writes a count no host can know: the bytes go to a
// counter buffer, 16 bytes for each control buffer's slot (one u32 a feedback buffer), which the next capture of the sequence starts from and DrawTransformFeedback draws by
// (vkCmdDrawIndirectByteCountEXT). Without it the particle update wrote nothing: no red particles at husks, none rising at a send-off, no glow on far items
enum { TFC = 4096 }; static struct { uint64_t ctl; uint32_t verts; uint8_t gs, ctr_ok, dirty; } g_tf_ctl[TFC];
static VkBuffer g_tfc_buf; static int g_tfc_cur = -1, g_bc_slot = -1;   // the counter buffer; the slot of the open sequence; a DrawTransformFeedback drawn by its counter
static int tfc_ready(void) {
    static int failed; if (g_tfc_buf || failed) return g_tfc_buf != VK_NULL_HANDLE;
    if (!vkCmdDrawIndirectByteCountEXT) { failed = 1; VKRED_ONCE(91, "transform feedback from a geometry shader: no vkCmdDrawIndirectByteCountEXT, its captures are dropped"); return 0; }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (VkDeviceSize)TFC * 16, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    VkDeviceMemory m; VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &g_tfc_buf)); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, g_tfc_buf, &rq);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, g_tfc_buf, m, 0));
    VKLOG("transform feedback from a geometry shader: counter buffer of %d slots", TFC); return 1;
}
static vkshader_t *xfb_shader(void) { return S.sh[2] && S.sh[2]->xfb ? S.sh[2] : S.sh[0]; }   // the last stage before rasterization captures
// Preserve the donor's known-write / GPU-producer order. Unlike copies and
// dispatches, a draw can otherwise leave an older UpdateUniformBuffer deferred
// until after its transform-feedback or linear-target writeback. Land those
// overlapping bytes before the draw, while no per-draw allocation exists.
static void graphics_updates_ready(void) {
    if (!vk_ubd_has_pending()) return;
    if (g_lin_back) for (int i = 0; i < S.rt_n && i < 8; i++) {
        const tex_t *t = S.rt_has_col[i] ? &S.rt_col[i] : NULL;
        if (t && t->mem && (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET) &&
                vk_ubd_overlaps((uintptr_t)t->mem, t->L.size)) { vk_end_pass_land(); return; }
    }
    const vkshader_t *s = xfb_shader();
    if (g_tf_on && V.has_xfb && g_xfb_on && s && s->xfb) for (int i = 0; i < 4; i++)
        if (s->xfb_stride[i] && g_tf[i].addr && vk_ubd_overlaps(g_tf[i].addr, g_tf[i].size)) { vk_end_pass_land(); return; }
}
static int xfb_begin(VkCommandBuffer cb) {   // inside the pass, after the pipeline is bound; 1 when a capture began, 2 when it counts on the GPU (a geometry shader)
    vkshader_t *vs = xfb_shader();
    if (!g_tf_on || !V.has_xfb || !vs || !vs->xfb || !g_xfb_on) return 0;
    int gs = vs == S.sh[2];
    if (gs && (g_tfc_cur < 0 || !tfc_ready())) return 0;
    vk_readback_unknown();   // capture extents need not match the input vertex count
    VkBuffer b[4]; VkDeviceSize o[4], n[4];
    for (int k = 0; k < 4; k++) {
        uint64_t from = gs ? 0 : g_tf_off[k];   // a counted capture is bound at the buffer's start: the counter says where it goes on
        vkpool_t *p = g_tf[k].addr ? vk_pool_of(g_tf[k].addr + from, 4) : NULL;
        if (vs->xfb_stride[k] && p && from < g_tf[k].size && vk_buf_at(g_tf[k].addr + from, 4, &b[k], &o[k])) {
            n[k] = g_tf[k].size - from; if (o[k] - p->boff + n[k] > p->hi - p->lo) n[k] = p->hi - p->lo - (o[k] - p->boff);   // (o is the buffer's offset: a slab slot's starts at boff)
        } else { vk_scratch(64, 64, &b[k], &o[k]); n[k] = 64; if (vs->xfb_stride[k]) VKRED_ONCE(83, "transform feedback buffer %d unbound, full or outside the memory pools: its capture is dropped", k); }
    }
    vkCmdBindTransformFeedbackBuffersEXT(cb, 0, 4, b, o, n);
    if (gs) { VkBuffer cbs[4] = {g_tfc_buf, g_tfc_buf, g_tfc_buf, g_tfc_buf}; VkDeviceSize co[4]; for (int k = 0; k < 4; k++) co[k] = (VkDeviceSize)g_tfc_cur * 16 + 4 * k;
        int resume = g_tf_ctl[g_tfc_cur].ctr_ok; vkCmdBeginTransformFeedbackEXT(cb, 0, 4, resume ? cbs : NULL, resume ? co : NULL); return 2; }
    vkCmdBeginTransformFeedbackEXT(cb, 0, 0, NULL, NULL);
    return 1;
}
static void xfb_end(VkCommandBuffer cb, int prim, uint32_t count, uint32_t inst, int xf) {   // after the draw: the capture ends and the bytes it wrote are counted
    void vk_gpu_wrote(uint64_t a, uint64_t n);
    if (xf == 2) {
        VkBuffer cbs[4] = {g_tfc_buf, g_tfc_buf, g_tfc_buf, g_tfc_buf}; VkDeviceSize co[4]; for (int k = 0; k < 4; k++) co[k] = (VkDeviceSize)g_tfc_cur * 16 + 4 * k;
        vkCmdEndTransformFeedbackEXT(cb, 0, 4, cbs, co); g_tf_in_pass = 1; g_tf_ctl[g_tfc_cur].dirty = 1;
        g_tf_ctl[g_tfc_cur].ctr_ok = 1; g_tf_ctl[g_tfc_cur].gs = 1;
        for (int k = 0; k < 4; k++) if (S.sh[2]->xfb_stride[k] && g_tf[k].addr) vk_gpu_wrote(g_tf[k].addr, g_tf[k].size);   // how much is only known on the GPU
        { static int n; if (n++ < 4) VKLOG("transform feedback: geometry shader %016llx captured, counted on the GPU (control buffer %#llx)", (unsigned long long)S.sh[2]->key, (unsigned long long)g_tf_ctl[g_tfc_cur].ctl); }
        return;
    }
    vkCmdEndTransformFeedbackEXT(cb, 0, 0, NULL, NULL);
    uint32_t v = xfb_verts(prim, count) * (inst ? inst : 1); g_tf_in_pass = 1; g_tf_verts += v;
    for (int k = 0; k < 4; k++) {
        uint64_t m = (uint64_t)v * S.sh[0]->xfb_stride[k]; if (!m || !g_tf[k].addr) continue;
        if (g_tf_off[k] + m > g_tf[k].size) m = g_tf[k].size > g_tf_off[k] ? g_tf[k].size - g_tf_off[k] : 0;
        if (m) vk_gpu_wrote(g_tf[k].addr + g_tf_off[k], m);
        g_tf_off[k] += m;
    }
}
// DrawTransformFeedback draws the vertices the captures ended into one control buffer wrote: counted since Begin (g_tf_verts) and kept by control buffer address at End / Pause
// (a table by address: Xenoblade Chronicles 3 gives every particle emitter a control buffer of its own, hundreds of them, 32 bytes apart)
static int tf_ctl_slot(uint64_t ctl, int add) {   // the entry of a control buffer; with add, a new one (the oldest in its probe range is replaced when they are all taken)
    unsigned h = (unsigned)((ctl >> 5) * 2654435761u) % TFC;
    for (int k = 0; k < 16; k++) { unsigned i = (h + (unsigned)k) % TFC; if (g_tf_ctl[i].ctl == ctl) return (int)i; if (!g_tf_ctl[i].ctl) return add ? (int)i : -1; }
    return add ? (int)h : -1;
}
static void tf_state(const p_tf_state *t) {
    switch (t->what & 3) {
    case 0: memset(g_tf_off, 0, sizeof g_tf_off); g_tf_verts = 0; g_tf_on = 1;   // Begin: written from the start of each buffer
        g_tfc_cur = tf_ctl_slot(t->ctl, 1); g_tf_ctl[g_tfc_cur].ctl = t->ctl; g_tf_ctl[g_tfc_cur].ctr_ok = 0; g_tf_ctl[g_tfc_cur].gs = 0; break;
    case 3: g_tf_on = 1; g_tfc_cur = tf_ctl_slot(t->ctl, 1); if (g_tf_ctl[g_tfc_cur].ctl != t->ctl) { g_tf_ctl[g_tfc_cur].ctl = t->ctl; g_tf_ctl[g_tfc_cur].ctr_ok = 0; g_tf_ctl[g_tfc_cur].gs = 0; } break;   // Resume: on from the bytes written
    default: g_tf_on = 0;                                                // End / Pause: what was captured is read by later draws (as vertices), after the barrier the next pass begins with
        if (g_tf_in_pass) { vk_end_pass(); g_tf_in_pass = 0; }
        int i = tf_ctl_slot(t->ctl, 1); g_tf_ctl[i].ctl = t->ctl; g_tf_ctl[i].verts = g_tf_verts;
        if (g_tf_ctl[i].gs && g_tf_ctl[i].dirty) {   // a counted capture: its bytes into the game's control buffer too (+0, one u32 a feedback buffer), for anything that reads it there
            VkBuffer b; VkDeviceSize o; g_tf_ctl[i].dirty = 0;
            if (vk_ubd_overlaps(t->ctl, 16)) vk_end_pass_land();
            if (vk_buf_at(t->ctl, 16, &b, &o)) { VkCommandBuffer cb = vk_cmd(); VkBufferCopy c = {(VkDeviceSize)i * 16, o, 16};
                VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
                vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL); vkCmdCopyBuffer(cb, g_tfc_buf, b, 1, &c);
                void vk_gpu_wrote(uint64_t a, uint64_t n); vk_gpu_wrote(t->ctl, 16); } }
    }
}
static void draw(const p_draw *d);
static void draw_tf(const p_draw_tf *t) {
    int i = tf_ctl_slot(t->ctl, 0);
    if (i < 0) { VKRED_ONCE(86, "DrawTransformFeedback with a control buffer no capture ended into (%#llx): nothing drawn", (unsigned long long)t->ctl); return; }
    if (g_tf_ctl[i].gs) {   // drawn by the counter its geometry shader's captures wrote (see tfc_ready)
        if (!g_tf_ctl[i].ctr_ok) return;
        p_draw d = {t->prim, 0, 1, 1, 0, 0, 0, 0, 0}; g_bc_slot = i; draw(&d); g_bc_slot = -1; return; }
    p_draw d = {t->prim, 0, (int32_t)g_tf_ctl[i].verts, 1, 0, 0, 0, 0, 0};
    if (d.count) draw(&d);
}
static void trace_draw(const char *kind, int prim, uint32_t count, uint32_t inst, int itype) {
    VKLOG("draw: %s prim %d count %u instances %u itype %d; shaders %016llx %016llx %016llx; targets %d (formats %d %d %d %d) depth format %d samples %u, pass %ux%u; viewport %.0f %.0f %.0f %.0f; streams:",
          kind, prim, count, inst, itype, (unsigned long long)(S.sh[0] ? S.sh[0]->key : 0), (unsigned long long)(S.sh[1] ? S.sh[1]->key : 0), (unsigned long long)(S.sh[2] ? S.sh[2]->key : 0),
          S.ncol, S.cfmt[0], S.cfmt[1], S.cfmt[2], S.cfmt[3], S.dfmt, S.samples, S.pass_w, S.pass_h, S.vp[0][0], S.vp[0][1], S.vp[0][2], S.vp[0][3]);
    for (int i = 0; i < S.rt_n; i++) if (S.rt_bad[i]) VKLOG("  colour target %d: not a texture object (first word %#x): left out", i, S.rt_bad[i]);
    for (int i = 0; i < S.rt_n; i++) if (S.rt_has_col[i]) { vkimg_t *im = vk_tex(&S.rt_col[i]); const tex_t *t = &S.rt_col[i];
        VKLOG("  colour target %d: serial %llu → image %p: %ux%ux%u layers %u levels %u samples %u fmt %d vtype %d; nvn target %d format %#x flags %#x stride %u size %llu pool %p+%#llx",
              i, (unsigned long long)t->serial, (void *)im, im ? im->w : 0, im ? im->h : 0, im ? im->d : 0, im ? im->layers : 0, im ? im->levels : 0, im ? im->samples : 0, im ? im->fmt : 0, im ? im->vtype : 0,
              t->d.target, t->d.format, t->d.flags, t->d.stride, (unsigned long long)t->L.size, (const void *)t->pool, (unsigned long long)t->off);
        if (S.rt_has_cview[i]) { const view_t *v = &S.rt_cview[i]; VKLOG("  its view: levels %d (%u+%u) layers %d (%u+%u) target %d (%u) format %d (%#x)",
              v->set_levels, v->base_level, v->nlevels, v->set_layers, v->min_layer, v->nlayers, v->set_target, v->target, v->set_format, v->format); } }
    if (S.rt_has_dep) { vkimg_t *im = vk_tex(&S.rt_dep); const tex_t *t = &S.rt_dep;
        VKLOG("  depth target: serial %llu → image %p: %ux%u fmt %d; nvn format %#x flags %#x size %llu pool %p+%#llx", (unsigned long long)t->serial, (void *)im, im ? im->w : 0, im ? im->h : 0,
              im ? im->fmt : 0, t->d.format, t->d.flags, (unsigned long long)t->L.size, (const void *)t->pool, (unsigned long long)t->off); }
    VKLOG("  scissor set %d: %d %d %d %d; depth range %.3f %.3f; viewport count first %.1f %.1f %.1f %.1f", S.sc_set, S.sc.x, S.sc.y, S.sc.w, S.sc.h, S.dnear, S.dfar, S.vp[0][0], S.vp[0][1], S.vp[0][2], S.vp[0][3]);
    vkshader_t *vsh = S.sh[0]; uint32_t in_mask = vsh ? vsh->local[0] : 0;
    for (int l = 0; l < 16; l++) if (in_mask >> l & 1) { uint32_t a = S.vattr[l]; VKLOG("  location %d: attrib state %#x (stream %u) stride %d divisor %d buffer %#llx +%llu", l, a, (a >> 16) & 0x1f,
        S.vstream[(a >> 16) & 0xf].stride, S.vstream[(a >> 16) & 0xf].divisor, (unsigned long long)S.vbuf[(a >> 16) & 0xf].address, (unsigned long long)S.vbuf[(a >> 16) & 0xf].size); }
}
// Vertex fetches past a stream's bound size. NVN binds each stream with a size (BindVertexBuffers), and Maxwell's fetch reads zeros past it; Vulkan's binding carries no
// size here (robustBufferAccess is off), so Adreno read on into whatever followed the stream in the pool. agl draws full-screen passes past their streams: Super Mario
// Odyssey's alNoiseShader 9 vertices from a 36-byte stream (one triangle) and an alProgramShader pass 18 vertices from 72 bytes, every frame in Cap Kingdom; the extra
// vertices made triangles of the pool's next bytes (on Metal the hard-edged mist slabs of the Cascade Kingdom, seedds/nxnative issue #558; issue #42 here, seams on
// volumetrics). For a direct draw, a stream whose last
// element read (the last vertex, the last instance of a per-instance stream, element 0 of a stride-0 stream) reaches past its bound size is bound as a copy of its bound
// bytes followed by zeros. Indexed and indirect draws are not bounded (their last element is not known without reading the indices or the arguments).
// DM_VK_VBOUND=0 (live): bound as before (A/B)
static uint32_t vfmt_bytes(VkFormat f) {   // a vertex attribute's bytes (the formats vertex_format returns)
    if (f >= VK_FORMAT_R8_UNORM && f <= VK_FORMAT_R8_SRGB) return 1;
    if (f >= VK_FORMAT_R8G8_UNORM && f <= VK_FORMAT_R8G8_SRGB) return 2;
    if (f >= VK_FORMAT_R8G8B8_UNORM && f <= VK_FORMAT_B8G8R8_SRGB) return 3;
    if (f >= VK_FORMAT_R8G8B8A8_UNORM && f <= VK_FORMAT_A2B10G10R10_SINT_PACK32) return 4;
    if (f >= VK_FORMAT_R16_UNORM && f <= VK_FORMAT_R16_SFLOAT) return 2;
    if (f >= VK_FORMAT_R16G16_UNORM && f <= VK_FORMAT_R16G16_SFLOAT) return 4;
    if (f >= VK_FORMAT_R16G16B16_UNORM && f <= VK_FORMAT_R16G16B16_SFLOAT) return 6;
    if (f >= VK_FORMAT_R16G16B16A16_UNORM && f <= VK_FORMAT_R16G16B16A16_SFLOAT) return 8;
    if (f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32_SFLOAT) return 4;
    if (f >= VK_FORMAT_R32G32_UINT && f <= VK_FORMAT_R32G32_SFLOAT) return 8;
    if (f >= VK_FORMAT_R32G32B32_UINT && f <= VK_FORMAT_R32G32B32_SFLOAT) return 12;
    if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || f == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) return 4;
    return 16;
}
static uint64_t g_vbound_n;
static void vbuf_bound(VkCommandBuffer cb, uint32_t first, uint32_t nvert, uint32_t binst, uint32_t inst) {
    vkshader_t *vsh = S.sh[0]; if (!g_vbound || !vsh || !nvert || !inst || (dbg_draw() & 2) || g_var_now == 5) return;
    uint32_t in_mask = vsh->local[0], int_mask = vsh->local[1] | vsh->local[2], sint_mask = vsh->local[1]; uint64_t need[16] = {0};
    for (int loc = 0; loc < 16; loc++) {
        if (!(in_mask >> loc & 1)) continue;
        va_st a; memcpy(&a, &S.vattr[loc], 4); if (!a.fmt || a.stream >= 16 || !S.vbuf[a.stream].address) continue;
        VkFormat f = vertex_format(a.fmt, int_mask >> loc & 1, sint_mask >> loc & 1); if (f == VK_FORMAT_UNDEFINED) continue;
        uint32_t s = a.stream, st = S.vstream[s].stride, dv = S.vstream[s].divisor;
        uint64_t last = !st ? 0 : dv ? (uint64_t)binst + (inst - 1) / dv : (uint64_t)first + nvert - 1, e;
        // Preserve the oversized-range rejection even when guest index arithmetic exceeds 64 bits.
        if (__builtin_mul_overflow(last, (uint64_t)st, &e) ||
            __builtin_add_overflow(e, (uint64_t)a.offset + vfmt_bytes(f), &e)) e = UINT64_MAX;
        if (e > need[s]) need[s] = e;
    }
    for (uint32_t s = 0; s < 16; s++) {
        uint64_t n = need[s], sz = S.vbuf[s].size; if (n <= sz || !sz) continue;
        if (n > (16u << 20)) { VKRED_ONCE(87, "vertex stream %u: a draw reads %llu bytes of a %llu-byte binding: not bounded", s, (unsigned long long)n, (unsigned long long)sz); continue; }
        VkBuffer b; VkDeviceSize o; uint8_t *p = vk_scratch(n, 16, &b, &o);
        vk_ubd_read(S.vbuf[s].address, sz, p); memset(p + sz, 0, (size_t)(n - sz));
        vkCmdBindVertexBuffers(cb, s, 1, &b, &o); g_bc.vb[s] = b; g_bc.vo[s] = o;
        if (g_vbound_n++ < 8) VKLOG("vertex stream %u: draw of %u vertices from %u (shader %016llx) reads %llu bytes past its bound %llu: bound as a copy padded with zeros",
                                    s, nvert, first, (unsigned long long)vsh->key, (unsigned long long)(n - sz), (unsigned long long)sz);
    }
}
// An indirect-count multi-draw (hle_nvn.c nvnCommandBufferMultiDrawElementsIndirectCount) arrives as one draw per record: only those below the u32 count the game's GPU culling wrote may be
// made. Drawn regardless, the records past it (stale, written for other meshes) put wrong geometry on the screen, at the camera angles where the count was low (MH Rise, big flat polygons and
// streaks). The whole group is one draw with a count at its first record, the rest are skipped: 1 skip this record, 0 draw it as the group (*cb, *co: the count) or, without the feature, alone
static int mdi_log_now(void) { static int64_t f = -2; if (f == -2) { const char *e = getenv("DM_VK_MDI_LOG"); f = e ? atoll(e) : -1; } return f >= 0 && (int64_t)g_tex_frame >= f && (int64_t)g_tex_frame < f + 2; }
static int mdi_group(uint64_t cnt, uint64_t ind, int i, int max, int stride, int rec, VkBuffer *cb, VkDeviceSize *co) {
    if (!cnt) return 0;
    static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_MDI"); on = e ? atoi(e) : 1; }   // 0: every record drawn, whatever the count
    static int64_t logf = -2; if (logf == -2) { const char *e = getenv("DM_VK_MDI_LOG"); logf = e ? atoll(e) : -1; }
    if (logf >= 0 && (int64_t)g_tex_frame >= logf && (int64_t)g_tex_frame < logf + 2 && !i && ind) {   // the count as the GPU copy holds it now (written by the GPU earlier) and as the CPU's memory has it; records with instances below and past it
        vkpool_t *cp = vk_pool_of(cnt, 4), *rp = vk_pool_of(ind, (uint64_t)stride * (uint64_t)max); uint32_t gc = ~0u, cc = 0; vk_ubd_read(cnt, 4, (uint8_t *)&cc);
        if (cp && cp->shadow) memcpy(&gc, cp->shadow + (cnt - cp->lo), 4);
        int below = 0, past = 0, zero = 0; if (rp && rp->shadow) for (int k = 0; k < max; k++) { uint32_t w[2]; memcpy(w, rp->shadow + (ind - rp->lo) + (uint64_t)k * (uint64_t)stride, 8); if (!w[0] || !w[1]) zero++; else if ((uint32_t)k < gc) below++; else past++; }
        VKLOG("[mdi] frame %llu count at %#llx (pool %#llx): GPU copy %u, CPU %u; max %d; records at %#llx (pool %#llx): %d live below the count, %d live past it, %d empty", (unsigned long long)g_tex_frame, (unsigned long long)cnt, (unsigned long long)(cp ? cp->lo : 0), gc, cc, max, (unsigned long long)ind, (unsigned long long)(rp ? rp->lo : 0), below, past, zero);
        static int nrec; if (max > 1 && rp && rp->shadow && nrec < 40) { nrec++; for (int k = 0; k < max && k < 8; k++) { uint32_t w[5]; memcpy(w, rp->shadow + (ind - rp->lo) + (uint64_t)k * (uint64_t)stride, sizeof w); VKLOG("[mdir] %#llx #%d: %u %u %u %d %u", (unsigned long long)ind, k, w[0], w[1], w[2], (int)w[3], w[4]); } } }
    if (!on) return 0;
    if (on == 2 || on == 3) { vkpool_t *cp = vk_pool_of(cnt, 4); int copied = cp && cp->shadow; if (copied != (on == 2)) return 0; }   // A/B: the count honoured only in copied pools (2) or only outside them (3)
    if (!V.has_draw_count || stride < rec || stride & 3 || (uint32_t)max > V.props.limits.maxDrawIndirectCount) { VKRED_ONCE(52, "multi-draw indirect with a count, not usable here (max %d, stride %d): every record drawn", max, stride); return 0; }
    if (i) return 1;
    if (!vk_buf_at(cnt, 4, cb, co)) { VKRED_ONCE(55, "multi-draw indirect: count outside the memory pools, nothing drawn"); return 1; }
    { static int n; if (!n++) VKLOG("multi-draw indirect with a count: drawn by the GPU's count (first: max %d, stride %d)", max, stride); }
    return 0;
}
static void draw(const p_draw *d) {
    if (g_rs_replay && vk_rs_cache_has_scaled())
        resolution_draw_preflight(0,0,d->count,0,d->ind,d->mdi_cnt,d->mdi_i,d->mdi_max,d->mdi_stride);
    graphics_updates_ready();
    graphics_cpu_ready();
    if (vk_replay_failure()) return;
    for (int st = 0; st < 3; st++) texel_snapshots(st, S.sh[st]);
    VkBuffer mcb = VK_NULL_HANDLE; VkDeviceSize mco = 0; if (mdi_group(d->mdi_cnt, d->ind, d->mdi_i, d->mdi_max, d->mdi_stride, 16, &mcb, &mco)) return;
    int prim = d->prim;
    // before prepare_draw, whose driver segment carries it (c0 + 0x644): set after it, each draw's segment had the draw before's. An indirect draw's is in GPU memory: 0
    g_draw_binst = d->ind ? 0 : (uint32_t)d->base_instance;
    if (!prepare_draw(prim == 7 ? 4 : prim, prim == 7, 0)) return;
    VkCommandBuffer cb = vk_cmd();
    int g_ok = draw_allowed(); if (g_ok == 2 || (g_tracing && g_x_tracepass >= 0)) trace_draw("draw", d->prim, (uint32_t)d->count, (uint32_t)d->instances, -1);
    if (g_tracing && g_x_tracepass >= 0 && !d->ind && S.vbuf[0].address) {   // the first vertices stream 0 gives the draw (with the deferred updates), every word as a float
        uint32_t st = S.vstream[0].stride ? S.vstream[0].stride : 16, nw = st / 4 < 16 ? st / 4 : 16;
        for (uint32_t v = 0; v < (uint32_t)d->count && v < 4; v++) { uint64_t o = (uint64_t)((uint32_t)d->first + v) * st; if (o + nw * 4 > S.vbuf[0].size) break;
            float w[16]; vk_ubd_read(S.vbuf[0].address + o, nw * 4, (uint8_t *)w); char t[400]; int k = 0; for (uint32_t i = 0; i < nw; i++) k += snprintf(t + k, sizeof t - k, " %g", w[i]);
            VKLOG("  vertex %u of stream 0 (+%llu):%s", (uint32_t)d->first + v, (unsigned long long)o, t); } }
    if (g_var_now == 10 && prim == 7) g_ok = 0; if (g_var_now == 11 && prim != 7) g_ok = 0;   // bisection: quads from the found draw on, or the rest
    { static int nq, nn; if (g_var_now) { if (prim == 7) nq++; else nn++; if ((nq + nn) % 50 == 1) VKLOG("draws from the found one on: %d quads, %d others", nq, nn); } }
    uint32_t inst = d->instances ? (uint32_t)d->instances : 1;
    { static int n; if (n < 12 && (d->ind || (uint32_t)d->count > (1u << 20) || inst > (1u << 16))) { n++;
        VKLOG("unusual draw: count %u instances %u indirect %#llx prim %d first %d", (unsigned)d->count, inst, (unsigned long long)d->ind, d->prim, d->first); } }
    if (d->ind) {
        VkBuffer b; VkDeviceSize o;
        if (g_tf_on && S.sh[0] && S.sh[0]->xfb) VKRED_ONCE(84, "indirect draw under transform feedback: not captured");
        if (!vk_buf_at(d->ind, mcb ? (uint64_t)d->mdi_stride * (uint64_t)d->mdi_max : 16, &b, &o)) VKRED_ONCE(53, "indirect draw arguments outside the memory pools");   // (an else after the nested if once went to the inner one)
        else if (!(dbg_draw() & 1) && g_ok) { if (mcb) vkCmdDrawIndirectCount(cb, b, o, mcb, mco, (uint32_t)d->mdi_max, (uint32_t)d->mdi_stride); else vkCmdDrawIndirect(cb, b, o, 1, 16); note_color_draw(1); }
        return;
    }
    if (prim == 7) {   // quads: the triangle list indices of one static buffer (built once), the first vertex as the vertex offset
        uint32_t nq = (uint32_t)d->count / 4; if (!nq) return;
        vbuf_bound(cb, (uint32_t)d->first, nq * 4, (uint32_t)d->base_instance, inst);
        if (g_tf_on && S.sh[0] && S.sh[0]->xfb) VKRED_ONCE(85, "quads under transform feedback: not captured");
        VkBuffer qb = quad_index_buffer(&nq);
        bc_index(cb, qb, 0, VK_INDEX_TYPE_UINT32); if (!(dbg_draw() & 1) && g_ok) { vkCmdDrawIndexed(cb, nq * 6, inst, 0, g_var_now == 4 ? 0 : d->first, (uint32_t)d->base_instance); note_color_draw(nq); } return; }
    if (prim == 2) VKRED_ONCE(54, "line loops drawn as line strips");
    vbuf_bound(cb, (uint32_t)d->first, (uint32_t)d->count, (uint32_t)d->base_instance, inst);
    if (g_bc_slot >= 0) {   // DrawTransformFeedback of a geometry shader's capture: its vertex count is the counter's bytes over the stream's stride
        vkshader_t *vsh = S.sh[0]; uint32_t st = 0;
        for (int loc = 0; vsh && loc < 16 && !st; loc++) if (vsh->local[0] >> loc & 1) { va_st a; memcpy(&a, &S.vattr[loc], 4); if (a.fmt && a.stream < 16) st = S.vstream[a.stream].stride; }
        if (!st) { VKRED_ONCE(92, "DrawTransformFeedback of a geometry shader's capture with no vertex stride: nothing drawn"); return; }
        // The particles' update draws last frame's capture this way while capturing this frame's (a sequence of its own): the capture goes around the draw as at any other
        if (!(dbg_draw() & 1) && g_ok) { int xf = xfb_begin(cb); vkCmdDrawIndirectByteCountEXT(cb, inst, (uint32_t)d->base_instance, g_tfc_buf, (VkDeviceSize)g_bc_slot * 16, 0, st); note_color_draw(1);
            if (xf == 2) xfb_end(cb, prim, 0, inst, xf); else if (xf) { vkCmdEndTransformFeedbackEXT(cb, 0, 0, NULL, NULL); VKRED_ONCE(93, "a vertex shader's capture around a DrawTransformFeedback of a counted capture: its bytes are not counted"); }
            { static int n; if (n++ < 6) VKLOG("transform feedback: DrawTransformFeedback by the counter of control buffer %#llx, stride %u%s", (unsigned long long)g_tf_ctl[g_bc_slot].ctl, st, xf == 2 ? ", captured again" : ""); } }
        return;
    }
    if (!(dbg_draw() & 1) && g_ok) { int xf = xfb_begin(cb); vkCmdDraw(cb, (uint32_t)d->count, inst, (uint32_t)d->first, (uint32_t)d->base_instance); note_color_draw(d->count > 0); if (xf) xfb_end(cb, prim, (uint32_t)d->count, inst, xf);
        if (g_guest_sharpness_bound && d->count > 0) {
            g_guest_sharpen_pending = g_tex_frame + 1;
            g_guest_sharpness_pending = (unsigned)g_guest_sharpness_bound;
        }
    }
}
// DM_VK_INDIRECT_LOG_AT=<present>: bounded, read-only diagnostics for GPU
// culling/indirect scene draws. A submitted draw with a valid pipeline may
// still rasterize nothing when its GPU-produced indirect count is zero. The
// CPU guest bytes and cached Vulkan-buffer shadow are NOT synchronized GPU
// readbacks; differences narrow the investigation but do not prove the count
// that the GPU ultimately consumed. Never stall rendering to inspect them.
static void indirect_log(const p_draw_idx *d) {
    static int64_t at = -1;
    static uint64_t checked = UINT64_MAX;
    // One getenv per present, not per indirect draw. A menu capture can rearm
    // this after the first battle has already issued millions of draws.
    if (checked != g_tex_frame) {
        checked = g_tex_frame;
        const char *e = getenv("DM_VK_INDIRECT_LOG_AT");
        at = e && *e ? atoll(e) : -1;
    }
    if (at < 0 || (int64_t)g_tex_frame < at || (int64_t)g_tex_frame >= at + 2 || !d->ind) return;
    static uint64_t frame = UINT64_MAX;
    static unsigned entries;
    if (frame != g_tex_frame) { frame = g_tex_frame; entries = 0; }
    if (entries++ >= 48) return;
    uint32_t guest[5] = {0}, shadow[5] = {0};
    vkpool_t *p = vk_pool_of(d->ind, sizeof guest);
    // This diagnostic must not read GPU-pending guest or shadow bytes.
    // The ordered input-capture copy is the authoritative alternative.
    if (vk_gpu_pending(d->ind,sizeof guest)) {
        VKLOG("[indirect] present %llu pass %d arguments %#llx: GPU write pending; CPU sample omitted",
              (unsigned long long)g_tex_frame,g_sub_pass-1,(unsigned long long)d->ind);
        return;
    }
    vk_ubd_read(d->ind, sizeof guest, (uint8_t *)guest);
    int has_shadow = p && p->shadow;
    if (has_shadow) memcpy(shadow, p->shadow + (d->ind - p->lo), sizeof shadow);
    VKLOG("[indirect] present %llu pass %d shader %016llx arguments %#llx: guest indices %u instances %u first %u base %d; pool shadow %sindices %u instances %u first %u base %d",
          (unsigned long long)g_tex_frame, g_sub_pass - 1,
          (unsigned long long)(S.sh[0] ? S.sh[0]->key : 0),
          (unsigned long long)d->ind,
          guest[0], guest[1], guest[2], (int32_t)guest[3],
          has_shadow ? "" : "unavailable; ", shadow[0], shadow[1], shadow[2], (int32_t)shadow[3]);
}
static void capture_indexed_inputs(const p_draw_idx *d, VkBuffer arguments, VkDeviceSize argument_offset,
                                   VkBuffer count_buffer, VkDeviceSize count_offset,
                                   VkBuffer indices, VkDeviceSize index_offset, VkIndexType type) {
    if (g_input_draws >= INPUT_PER_PASS ||
        !input_capture_matches(S.sh[0]->key, S.sh[1] ? S.sh[1]->key : 0)) return;
    input_sample_t sample = {
        .present = g_tex_frame, .submission = g_set_epoch, .pass = g_sub_pass - 1,
        .draw = g_vkst.draws, .dispatches = g_vkst.dispatches, .vs = S.sh[0]->key,
        .fs = S.sh[1] ? S.sh[1]->key : 0, .gs = S.sh[2] ? S.sh[2]->key : 0,
        .index_type = type, .stream = -1,
    };
    unsigned index_bytes = d->itype == 0 ? 1 : d->itype == 1 ? 2 : 4;
    if (d->ind) {
        unsigned stride = count_buffer ? (unsigned)d->mdi_stride : 20;
        unsigned max = count_buffer ? (unsigned)d->mdi_max : 1;
        unsigned records = 1 + (INPUT_BYTES - 20) / stride;
        if (records > max) records = max;
        sample.stride = stride;
        sample.count = max;
        sample.binding_extent = (uint64_t)(max - 1) * stride + 20;
        if (!input_capture_add(sample, "indexed-indirect", d->ind, arguments, argument_offset,
                               (uint64_t)(records - 1) * stride + 20, 0)) return;
        if (count_buffer) {
            input_sample_t count = sample;
            count.stride = 4;
            count.binding_extent = 4;
            input_capture_add(count, "draw-count", d->mdi_cnt, count_buffer, count_offset, 4, 0);
        }
        sample.stride = index_bytes;
        sample.count = 0;
        sample.binding_extent = 0; // Vulkan's vkCmdBindIndexBuffer has no explicit size.
        input_capture_add(sample, "index-binding-prefix", d->ibuf, indices, index_offset, INPUT_BYTES, 1);
    } else {
        sample.vertex_offset = d->base_vertex;
        sample.first_instance = (uint32_t)d->base_instance;
        sample.instances = d->instances ? (uint32_t)d->instances : 1;
        if (!input_capture_direct(sample, d->ibuf, indices, index_offset, index_bytes,
                                  (unsigned)d->count)) return;
    }
    ++g_input_draws;
    input_capture_draw_descriptors(&sample);
    sample.count = 0;
    // A prefix is only a sample of the binding. Draw offsets can point
    // beyond it even when the complete index range fits.
    for (unsigned i = 0; i < g_input_key.nbind; i++) {
        unsigned binding = g_input_key.bind[i].binding;
        if (binding >= 16) continue; // default attributes have no guest pool
        sample.stream = (int)binding;
        sample.stride = g_input_key.bind[i].stride;
        sample.divisor = g_input_key.bind[i].divisor;
        sample.attr_count = 0;
        for (unsigned a = 0; a < g_input_key.nattr; a++) {
            if (g_input_key.attr[a].binding != binding) continue;
            if (sample.attr_count == sizeof sample.attr / sizeof sample.attr[0]) break;
            unsigned n = sample.attr_count++;
            sample.attr[n].location = g_input_key.attr[a].loc;
            sample.attr[n].format = g_input_key.attr[a].fmt;
            sample.attr[n].offset = g_input_key.attr[a].off;
        }
        uint64_t size = S.vbuf[binding].size;
        sample.binding_extent = size;
        input_capture_add(sample, "vertex-binding-prefix", S.vbuf[binding].address,
                          g_bc.vb[binding], g_bc.vo[binding], size < INPUT_BYTES ? size : INPUT_BYTES, 1);
    }
}
static void draw_idx(const p_draw_idx *d) {
    if (g_rs_replay && vk_rs_cache_has_scaled())
        resolution_draw_preflight(d->ibuf,d->itype,d->count,1,d->ind,d->mdi_cnt,d->mdi_i,d->mdi_max,d->mdi_stride);
    graphics_updates_ready();
    graphics_cpu_ready();
    if (vk_replay_failure()) return;
    for (int st = 0; st < 3; st++) texel_snapshots(st, S.sh[st]);
    VkBuffer mcb = VK_NULL_HANDLE; VkDeviceSize mco = 0; if (mdi_group(d->mdi_cnt, d->ind, d->mdi_i, d->mdi_max, d->mdi_stride, 20, &mcb, &mco)) return;
    int prim = d->prim;
    g_draw_binst = d->ind ? 0 : (uint32_t)d->base_instance;   // before prepare_draw (see draw)
    int temporal_draw = 0;
    if (!d->ind && d->count > 0 && prim != 7 && S.sh[1] && S.sh[1]->guest_filter_certified &&
        (dm_spatial_mode() == SP_SGSR2 || (dm_spatial_mode()==SP_FSR1 && guest_staged_enabled() && dm_fsr_sharpness()>0))) {
        VkBuffer indices;
        VkDeviceSize offset;
        unsigned stride = d->itype == 0 ? 1 : d->itype == 1 ? 2 : 4;
        temporal_draw = vk_buf_at(d->ibuf, (uint64_t)d->count * stride, &indices, &offset) &&
                        offset % stride == 0;
    }
    if (!prepare_draw(prim == 7 ? 4 : prim, 1, temporal_draw)) return;
    VkCommandBuffer cb = vk_cmd();
    int g_ok = draw_allowed(); if (g_ok == 2 || (g_tracing && g_x_tracepass >= 0)) trace_draw("indexed draw", d->prim, (uint32_t)d->count, (uint32_t)d->instances, d->itype);
    if (d->ind && g_tracing && g_x_tracepass >= 0) { uint32_t w[5]; vk_ubd_read(d->ind, 20, (uint8_t *)w);   // the arguments as the CPU sees them now (a GPU writer's last merged copy)
        VKLOG("  indirect arguments at %#llx: count %u instances %u first index %u base vertex %d base instance %u", (unsigned long long)d->ind, w[0], w[1], w[2], (int)w[3], w[4]); }
    if (g_tracing && g_x_tracepass >= 0 && !d->ind && S.vbuf[0].address && d->ibuf) {   // the vertices of the first indices, stream 0, every word as a float (as draw does)
        uint32_t st = S.vstream[0].stride ? S.vstream[0].stride : 16, nw = st / 4 < 16 ? st / 4 : 16, isz = d->itype == 0 ? 1 : d->itype == 1 ? 2 : 4;
        for (uint32_t i = 0; i < (uint32_t)d->count && i < 6; i++) { uint8_t ix[4] = {0}; vk_ubd_read(d->ibuf + (uint64_t)i * isz, isz, ix);
            uint32_t v = isz == 1 ? ix[0] : isz == 2 ? (uint32_t)(ix[0] | ix[1] << 8) : (uint32_t)(ix[0] | ix[1] << 8 | ix[2] << 16 | (uint32_t)ix[3] << 24);
            uint64_t o = (uint64_t)((int64_t)v + d->base_vertex) * st; if (o + nw * 4 > S.vbuf[0].size) break;
            float w[16]; vk_ubd_read(S.vbuf[0].address + o, nw * 4, (uint8_t *)w); char t[400]; int k = 0; for (uint32_t j = 0; j < nw; j++) k += snprintf(t + k, sizeof t - k, " %g", w[j]);
            VKLOG("  index %u → vertex %u of stream 0 (+%llu):%s", i, v, (unsigned long long)o, t); } }
    if (g_var_now == 11) g_ok = 0;
    VkIndexType it = d->itype == 0 ? VK_INDEX_TYPE_UINT8_EXT : d->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    uint32_t isz = d->itype == 0 ? 1 : d->itype == 1 ? 2 : 4;
    VkDeviceSize io;
    uint64_t index_bytes = !d->ind && d->count > 0 ? (uint64_t)d->count * isz : 0;
    VkBuffer ib = primitive_buffer(d->ibuf, index_bytes, &io, 3);
    if (!ib) { VKRED_ONCE(56, "index buffer outside the memory pools"); return; }
    if (g_ubolog_key && S.sh[0] && S.sh[0]->key == g_ubolog_key && g_ubolog_n > 0) {   // DM_VK_UBO_LOG: the index data the draw reads (CPU view at replay)
        const uint8_t *ix = (const uint8_t *)(uintptr_t)d->ibuf; uint64_t h = 1469598103934665603ull; uint32_t mn = ~0u, mx = 0;
        for (uint32_t i = 0; i < (uint32_t)d->count; i++) { uint32_t v = isz == 1 ? ix[i] : isz == 2 ? ((const uint16_t *)ix)[i] : ((const uint32_t *)ix)[i]; h = (h ^ v) * 1099511628211ull; if (v < mn) mn = v; if (v > mx) mx = v; }
        VKLOG("ubo: present %llu index buffer %#llx count %d base vertex %d indirect %#llx hash %016llx range %u..%u", (unsigned long long)g_tex_frame, (unsigned long long)d->ibuf, d->count, d->base_vertex,
              (unsigned long long)d->ind, (unsigned long long)h, mn, mx);
        if (S.vbuf[0].address && mn != ~0u) { uint32_t st = S.vstream[0].stride ? S.vstream[0].stride : 12; uint64_t v0 = (uint64_t)(int64_t)d->base_vertex + mn;   // the first vertex this draw reads, every word
            if ((v0 + 1) * st <= S.vbuf[0].size) { const float *vf = (const float *)(uintptr_t)(S.vbuf[0].address + v0 * st); char t[512]; int k = 0;
                for (uint32_t i = 0; i < st / 4 && i < 24; i++) k += snprintf(t + k, sizeof t - k, " %g", vf[i]);
                VKLOG("ubo: present %llu first vertex read (%llu):%s", (unsigned long long)g_tex_frame, (unsigned long long)v0, t); } }
        static uint64_t dumped; if (dumped != h && S.vbuf[0].address && d->count <= 4096) { dumped = h; char t[1024]; int k = 0; uint32_t i0 = 0;   // once per index data: every index,
            for (uint32_t i = 0; i < (uint32_t)d->count; i++) { uint32_t v = isz == 1 ? ix[i] : isz == 2 ? ((const uint16_t *)ix)[i] : ((const uint32_t *)ix)[i];   // then every word of stream 0's vertices
                k += snprintf(t + k, sizeof t - k, " %u", v); if (k > 900 || i + 1 == (uint32_t)d->count) { VKLOG("ubo: indices from %u:%s", i0, t); k = 0; i0 = i + 1; } }
            uint32_t st = S.vstream[0].stride ? S.vstream[0].stride : 12, nv = (uint32_t)(S.vbuf[0].size / st);
            for (uint32_t i = 0; i < nv && i <= mx; i++) { const float *vf = (const float *)(uintptr_t)(S.vbuf[0].address + (uint64_t)i * st);   // every word of stream 0's vertex (up to 8)
                for (uint32_t w = 0; w < st / 4 && w < 8; w++) k += snprintf(t + k, sizeof t - k, "%s%g", w ? "," : " ", vf[w]);
                if (k > 800 || i + 1 == nv || i == mx) { VKLOG("ubo: vertices to %u:%s", i, t); k = 0; } } } }
    uint32_t inst = d->instances ? (uint32_t)d->instances : 1;
    { static int n; if (n < 12 && (d->itype == 0 || d->ind || (uint32_t)d->count > (1u << 20) || inst > (1u << 16))) { n++;
        VKLOG("unusual indexed draw: itype %d count %u instances %u indirect %#llx prim %d base vertex %d", d->itype, (unsigned)d->count, inst, (unsigned long long)d->ind, d->prim, d->base_vertex); } }
    if (d->ind) { indirect_log(d); VkBuffer b; VkDeviceSize o; bc_index(cb, ib, io, it); if (!vk_buf_at(d->ind, mcb ? (uint64_t)d->mdi_stride * (uint64_t)d->mdi_max : 20, &b, &o)) VKRED_ONCE(97, "indexed indirect draw arguments outside the memory pools");
        else if (!(dbg_draw() & 1) && g_ok) {
            if (g_input_capture && g_pd_state == 1 && !(dbg_draw() & 2))
                capture_indexed_inputs(d, b, o, mcb, mco, ib, io, it);
            if (mcb) vkCmdDrawIndexedIndirectCount(cb, b, o, mcb, mco, (uint32_t)d->mdi_max, (uint32_t)d->mdi_stride);
            else vkCmdDrawIndexedIndirect(cb, b, o, 1, 20);
            note_color_draw(1);
        }
        return;
    }
    if (prim == 7) { VkBuffer b; VkDeviceSize o; int n = quad_indices((uint32_t)d->count, (const uint8_t *)(uintptr_t)d->ibuf, d->itype, 0, &b, &o); if (!n) return;
        bc_index(cb, b, o, VK_INDEX_TYPE_UINT32); if (!(dbg_draw() & 1) && g_ok) { vkCmdDrawIndexed(cb, (uint32_t)n, inst, 0, d->base_vertex, (uint32_t)d->base_instance); note_color_draw((unsigned)n); } return; }
    if (io % isz) { VKRED_ONCE(57, "index buffer offset not aligned to its index size"); return; }
    bc_index(cb, ib, io, it);
    if (!(dbg_draw() & 1) && g_ok) {
        // Direct draws are opt-in and shader-filtered so they cannot consume
        // the generic capture's budget before the indirect samples arrive.
        if (g_input_capture && g_input_vs && g_pd_state == 1 && !(dbg_draw() & 2))
            capture_indexed_inputs(d, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, 0, ib, io, it);
        int xf = xfb_begin(cb);
        vkCmdDrawIndexed(cb, (uint32_t)d->count, inst, 0, d->base_vertex, (uint32_t)d->base_instance);
        note_color_draw(d->count > 0);
        if (g_guest_filter_bound == SP_SGSR2) guest_flow.drawn = 1;
        if (easu_timing.mark_draw && d->count>0 && easu_timing.sharpness==(unsigned)g_guest_sharpness_bound)
            easu_timing.drawn=1;
        if (g_guest_sharpness_bound && d->count > 0) {
            g_guest_sharpen_pending = g_tex_frame + 1;
            g_guest_sharpness_pending = (unsigned)g_guest_sharpness_bound;
        }
        if (g_guest_filter_bound && d->count > 0) {
            static unsigned logged;
            unsigned mode_bit = 1u << g_guest_filter_bound;
            if (!(logged & mode_bit))
                VKLOG("[upscale] guest %s variant recorded: frame %llu, attachment %ux%u",
                      spatial_mode_name(g_guest_filter_bound), (unsigned long long)g_tex_frame,
                      P_att[0].w, P_att[0].h);
            logged |= mode_bit;
        }
        if (xf) xfb_end(cb, prim, (uint32_t)d->count, inst, xf);
    }
}
static nvn_hmap g_cpipes = {.klen = 32};   // {shader, integer texel masks, R32 storage texel mask}
static pthread_mutex_t g_cpipe_mu = PTHREAD_MUTEX_INITIALIZER;   // the replay thread and compute_warm
static int g_compute_alt;
// The recorder and prewarm worker each compile at most one key at a time.
// A key claimed by either must not be compiled by both concurrently.
static pthread_cond_t g_cpipe_ready = PTHREAD_COND_INITIALIZER;
static uint64_t g_cpipe_warm_key[4], g_cpipe_demand_key[4];
static int g_cpipe_warming, g_cpipe_demand;
uint64_t g_compute_attempts, g_compute_failed, g_compute_compile_ns, g_compute_wait_ns;
static VkPipeline compute_build(vkshader_t *cs, uint64_t um, uint64_t im, uint64_t r32) {   // (VkPipeline)1 when it fails
    compute_fault fault={0};
    if (!g_spv_alt && compute_fault_match(&fault,cs,um,im,r32)) {
        VKLOG("[RED] suppressing previously crashed compute variant %016llx on this driver (DM_VK_COMPUTE_CRASH_SKIP=0 retries)",(unsigned long long)cs->key);
        return (VkPipeline)1;
    }
    VkDescriptorSetLayout dsl[5] = {cs->dsl}; VkPipeline p;
    int bs = build_begin();   // (the crash dump's note: build_pipeline)
    if (bs >= 0) { snprintf(g_build[bs].what, sizeof g_build[bs].what, "compute pipeline, shader %016llx, integer-texel views %#llx/%#llx", (unsigned long long)cs->key, (unsigned long long)um, (unsigned long long)im); g_build[bs].phase = 1; }
    // DM_VK_SPV_ALT=1 in env.txt (with DM_VK_SPV_DIR): compute shaders take the alternative code too, from the start (compute_warm builds them all then, and they are kept)
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, vk_sg_pin(VK_SHADER_STAGE_COMPUTE_BIT, cs->local), 0, VK_SHADER_STAGE_COMPUTE_BIT, vk_shader_module(cs, um, im, r32, g_compute_alt && !um && !im && !r32 ? 1u << 31 : 0, 0), "main", NULL}, vk_pipeline_layout(dsl, 1), VK_NULL_HANDLE, -1};   // (pNext: DM_VK_SUBGROUP_PIN)
    if (!ci.stage.module) {
        LOG("[RED] [vk] compute shader variant unavailable: %016llx", (unsigned long long)cs->key);
        build_end(bs);return (VkPipeline)1;
    }
    if (bs >= 0) { g_build[bs].fault=fault; g_build[bs].phase = 2; }
    VkResult r = vkCreateComputePipelines(V.dev, V.pcache, 1, &ci, NULL, &p); build_end(bs);
    if (!r) vk_pipeline_cache_changed();
    if (r) { LOG("[RED] [vk] compute pipeline failed: %016llx", (unsigned long long)cs->key); p = (VkPipeline)1; }
    return p;
}
// Record a small set of successfully used variants. The history worker owns
// the file and never makes replay wait for a write or a background compile.
#include "gfx_vk_compute_history.h"
static pthread_mutex_t g_ch_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ch_cv = PTHREAD_COND_INITIALIZER;
typedef struct { vk_compute_key key; int slow; } compute_observation;
static compute_observation g_ch_pending[VK_COMPUTE_HISTORY_MAX];
static unsigned g_ch_pending_count;
static int g_ch_full;
static int g_ch_enabled;
static void compute_record(const uint64_t ck[4], int slow) {
    if (!g_ch_enabled) return;
    pthread_mutex_lock(&g_ch_mu);
    if (g_ch_pending_count < VK_COMPUTE_HISTORY_MAX && (!g_ch_full || slow)) {
        compute_observation *entry = &g_ch_pending[g_ch_pending_count++];
        memcpy(entry->key.word, ck, sizeof(entry->key.word));
        entry->slow = slow;
        pthread_cond_signal(&g_ch_cv);
    }
    pthread_mutex_unlock(&g_ch_mu);
}
static int compute_warm_key(const uint64_t ck[4],int history) {
    // A history worker must eventually reach its persistence loop even if
    // gameplay never provides another quiet admission window. Generic
    // bundle warmup has no writer to service and can keep waiting.
    unsigned waits=0;
    for (;;) {
        pthread_mutex_lock(&g_cpipe_mu);
        int done=nvn_hm_get(&g_cpipes,ck)!=NULL ||
            (g_cpipe_demand && !memcmp(g_cpipe_demand_key,ck,sizeof g_cpipe_demand_key));
        pthread_mutex_unlock(&g_cpipe_mu);
        if (done) return 0;
        if (vk_prewarm_try(&g_prewarm_admission,tnow(),dm_front_lifecycle_epoch())) break;
        if (history && waits>=100) return -1; // ~2 s of denied admission
        if (history) ++waits;
        const struct timespec delay={0,20000000};
        nanosleep(&delay,NULL);
    }
    pthread_mutex_lock(&g_cpipe_mu);
    int have = nvn_hm_get(&g_cpipes, ck) != NULL ||
        (g_cpipe_demand && !memcmp(g_cpipe_demand_key, ck, sizeof g_cpipe_demand_key));
    if (!have) {
        memcpy(g_cpipe_warm_key, ck, sizeof g_cpipe_warm_key);
        g_cpipe_warming = 1;
    }
    pthread_mutex_unlock(&g_cpipe_mu);
    if (have) { vk_prewarm_release(&g_prewarm_admission); return 0; }
    vkshader_t *cs = vk_shader(ck[0], 5);
    VkPipeline p = cs ? compute_build(cs, ck[1], ck[2], ck[3]) : (VkPipeline)1;
    pthread_mutex_lock(&g_cpipe_mu);
    // A speculative failure leaves the key available for demand.
    if (p != (VkPipeline)1) nvn_hm_put(&g_cpipes, ck, p);
    g_cpipe_warming = 0;
    pthread_cond_broadcast(&g_cpipe_ready);
    pthread_mutex_unlock(&g_cpipe_mu);
    vk_prewarm_release(&g_prewarm_admission);
    return p != (VkPipeline)1;
}
static void compute_history(const char *path) {
    vk_compute_key known[VK_COMPUTE_HISTORY_MAX];
    compute_observation pending[VK_COMPUTE_HISTORY_MAX];
    FILE *f = fopen(path, "rb");
    unsigned n = f ? vk_compute_history_read(f, known) : 0;
    if (f) fclose(f);
    vk_compute_key seed[VK_COMPUTE_HISTORY_STARTUP];
    unsigned seeds = vk_compute_history_seeds(getenv("DM_VK_COMPUTE_WARM_SEEDS"), seed);
    unsigned seeded = 0;
    int deferred=0;
    uint64_t seed_start = tick();
    for (unsigned i = 0; i < seeds; i++)
        if (vk_shader_stage(seed[i].word[0]) == 5) {
            int result=compute_warm_key(seed[i].word,1);
            if (result<0) {deferred=1;break;}
            seeded+=(unsigned)result;
        }
    if (seeds) VKLOG("compute prewarm from profile: %u of %u variants in %.0f ms",
                    seeded, seeds, (tick() - seed_start) / 1e6);
    unsigned made = 0;
    uint64_t t0 = tick();
    for (unsigned i = 0; i < n && !deferred; i++) {
        int result=compute_warm_key(known[i].word,1);
        if (result<0) break;
        made+=(unsigned)result;
    }
    VKLOG("compute prewarm from history: %u of %u observed variants in %.0f ms", made, n, (tick() - t0) / 1e6);
    for (;;) {
        pthread_mutex_lock(&g_ch_mu);
        g_ch_full = n == VK_COMPUTE_HISTORY_MAX;
        while (!g_ch_pending_count) pthread_cond_wait(&g_ch_cv, &g_ch_mu);
        unsigned count = g_ch_pending_count;
        memcpy(pending, g_ch_pending, count * sizeof(*pending));
        g_ch_pending_count = 0;
        pthread_mutex_unlock(&g_ch_mu);
        unsigned changed = 0;
        for (unsigned i = 0; i < count; i++)
            changed += vk_compute_history_observe(known, &n, &pending[i].key, pending[i].slow);
        if (changed) {
            if (vk_compute_history_save(path, known, n))
                VKLOG("compute prewarm history: saved %u variants (%u new)", n, changed);
            else VKLOG("compute prewarm history could not be saved");
        }
    }
}
static void *compute_warm(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk compute warm"); setpriority(PRIO_PROCESS, 0, 10);
    if (g_ch_enabled) {
        const char *dir = getenv("DM_VK_PCACHE_DIR");
        if (!dir || !*dir) dir = getenv("DM_ROOT");
        char path[1024];
        int len = dir ? snprintf(path, sizeof path, "%s/vk_compute_history.bin", dir) : -1;
        if (len > 0 && len < (int)sizeof path) compute_history(path);
        return NULL;
    }
    int vk_shader_keys(uint32_t stage, uint64_t *out, int max); static uint64_t keys[4096]; int n = vk_shader_keys(5, keys, 4096), made = 0; uint64_t t0 = tick();
    // Preserve the original base-variant prewarm for smaller shader bundles.
    { const char *e = getenv("DM_VK_COMPUTE_WARM_MAX"); int cap = e ? atoi(e) : 256;
      if (n > cap) { VKLOG("compute pipelines made ahead: none, the bundle has %d%s compute shaders (more than %d, DM_VK_COMPUTE_WARM_MAX)", n, n == 4096 ? " or more" : "", cap); return NULL; } }
    for (int i = 0; i < n; i++) {
        uint64_t ck[4] = {keys[i], 0, 0};
        made += compute_warm_key(ck,0);
    }
    VKLOG("compute pipelines made ahead: %d of %d compute shaders in %.0f ms", made, n, (tick() - t0) / 1e6);
    return NULL;
}
static void compute_warm_start(void) {
    const char *alt = getenv("DM_VK_SPV_ALT");
    g_compute_alt = alt && atoi(alt);
    if (getenv("DM_VK_NOPREWARM")) return;
    const char *history = getenv("DM_VK_COMPUTE_WARM_HISTORY");
    const char *seeds = getenv("DM_VK_COMPUTE_WARM_SEEDS");
    // Profiles with observed variants can prewarm those even when the
    // whole shader bundle exceeds the generic startup limit.
    g_ch_enabled = !g_compute_alt && (history ? atoi(history) != 0 : seeds && *seeds);
    pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, compute_warm, NULL)) g_ch_enabled = 0;
    pthread_attr_destroy(&a);
}
// Validate all three indirect argument words before recording any copy. A pool can have several VkBuffers (chunks), and a slab's
// buffer begins at boff. CPU memory is not a source: a preceding GPU command may generate these counts during this submission.
static int dispatch_indirect_spans(uint64_t addr, VkBuffer src[3], VkBufferCopy spans[3]) {
    if ((addr & 3) || addr > UINT64_MAX - 12) return 0;
    uint64_t base = 0, end = 0; int n = 0;
    for (unsigned i = 0; i < 3; i++) {
        uint64_t a = addr + 4 * i; vkpool_t *p = vk_pool_of(a, 4);
        if (!p || !p->buf || a < p->lo || a >= p->hi || p->hi - a < 4 || a < p->base || a >= p->end || p->end - a < 4) return 0;
        if (!i) { base = p->base; end = p->end; if (end - addr < 12) return 0; }
        else if (p->base != base || p->end != end) return 0;
        uint64_t off = a - p->lo;
        if (p->boff > UINT64_MAX - off) return 0;
        off += p->boff;
        if ((off & 3) || off > UINT64_MAX - 4) return 0;
        if (n && src[n - 1] == p->buf && spans[n - 1].srcOffset + spans[n - 1].size == off) spans[n - 1].size += 4;
        else { src[n] = p->buf; spans[n++] = (VkBufferCopy){off, 4 * i, 4}; }
    }
    return n;
}
// Retain unrelated scaled images for a narrowly classified direct dispatch.
// Do not change group counts: no storage-image output grid is virtualized.
// Only one exact storage descriptor and the bounded SPIR-V constant-fill
// proof qualify. The immutable descriptor snapshot is shared with replay.
static int resolution_compute_fill_target(const vkshader_t *cs,const p_dispatch *d,const uint64_t *images,
                                           const tex_t **out,const view_t **view) {
    if (!cs || !d || d->ind || d->x<=0 || d->y<=0 || d->z!=1 ||
        cs->stage!=5 || cs->nbind!=1 || !cs->b) return 0;
    const dmsv_bind *b=cs->b;
    if (b->kind!=RK_IMG || b->desc!=RD_STORAGE || b->count!=1 || b->dim!=1 ||
        (b->flags&3) || b->samp==RS_UBO || !nx_rs_storage_spv_supported(b->fmt) || b->reg<0 || b->reg>=32 ||
        !nx_rs_compute_constant_fill_format(cs->spv,cs->nspv,b->binding,cs->local,b->fmt)) return 0;
    int tid=vk_host_tid(images[b->reg]);
    const tex_t *t=NULL; const view_t *v=NULL;
    if (!tid || !vk_tex_by_id(tid,&v,&t) || !t || !t->pool ||
        !(t->pool->flags&NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) ||
        !(t->d.flags&NVN_TEXTURE_FLAGS_IMAGE) || nx_rs_storage_spv_format(t->d.format)!=b->fmt ||
        t->d.target!=NVN_TEXTURE_TARGET_2D || t->d.levels!=1 || t->d.depth!=1 || t->d.samples>1 ||
        !nx_rs_texture_identity_swizzle(t) || t->has_layout || t->has_pkg_data || !nx_rs_view_equivalent(t,v)) return 0;
    *out=t;*view=v;
    return 1;
}
// Copy descriptor wrappers immediately: vk_tex_by_id returns thread-local
// scratch, which the next lookup overwrites.
static int resolution_compute_transform_targets(const vkshader_t *cs,const p_dispatch *d,
        const uint64_t *textures,const uint64_t *images,tex_t out[2],view_t views[2]) {
    if (!cs || !d || d->ind || d->x<=0 || d->y<=0 || d->z!=1 ||
        cs->stage!=5 || cs->nbind!=2 || !cs->b) return 0;
    const dmsv_bind *bind[2]={0};
    for (unsigned i=0;i<2;i++) {
        const dmsv_bind *b=&cs->b[i];
        unsigned storage=b->kind==RK_IMG;
        if ((!storage && b->kind!=RK_TEX) || bind[storage] ||
            b->desc!=(storage?RD_STORAGE:RD_SAMPLED) || b->count!=1 ||
            b->dim!=1 || (b->flags&3) || b->samp==RS_UBO ||
            b->reg<0 || b->reg>=(storage?32:256) || (storage && !nx_rs_storage_spv_supported(b->fmt))) return 0;
        bind[storage]=b;
    }
    if (!bind[0] || !bind[1] ||
        !nx_rs_compute_pointwise_format(cs->spv,cs->nspv,bind[0]->binding,bind[1]->binding,cs->local,bind[1]->fmt)) return 0;
    for (unsigned i=0;i<2;i++) {
        uint64_t handle=i?images[bind[i]->reg]:vk_tex_slot_handle(textures,images,(unsigned)bind[i]->reg);
        int tid=vk_host_tid(handle);
        const tex_t *t=NULL;const view_t *v=NULL;
        if (!tid || !vk_tex_by_id(tid,&v,&t) || !t || !t->pool ||
            !(t->pool->flags&NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) ||
            (i && !(t->d.flags&NVN_TEXTURE_FLAGS_IMAGE)) || !nx_rs_storage_spv_format(t->d.format) ||
            (i && nx_rs_storage_spv_format(t->d.format)!=bind[1]->fmt) ||
            t->d.target!=NVN_TEXTURE_TARGET_2D || t->d.levels!=1 || t->d.depth!=1 || t->d.samples>1 ||
            !nx_rs_texture_identity_swizzle(t) || t->has_layout || t->has_pkg_data || !nx_rs_view_equivalent(t,v)) return 0;
        out[i]=*t;views[i]=v?*v:(view_t){0};
    }
    return out[0].mem!=out[1].mem && out[0].d.width==out[1].d.width && out[0].d.height==out[1].d.height;
}
static int resolution_compute_fill_grid(const vkshader_t *cs,const p_dispatch *d,
                                         uint32_t lw,uint32_t lh,uint32_t pw,uint32_t ph,uint32_t out[3]) {
    uint32_t groups[3]={(uint32_t)d->x,(uint32_t)d->y,(uint32_t)d->z};
    return pw!=lw && ph!=lh && nx_rs_compute_grid(groups,cs->local,lw,lh,pw,ph,out) &&
        out[0]<=V.props.limits.maxComputeWorkGroupCount[0] &&
        out[1]<=V.props.limits.maxComputeWorkGroupCount[1];
}
static int resolution_preflight_compute(const vkshader_t *cs, const p_dispatch *d) {
    // exec_ops has checked the original logical dispatch against the actual
    // published backing, and supplies only the proven physical grid here.
    if (g_rs_compute_fill_active) return 1;
    if (!cs || !d || cs->stage!=5 || cs->nbind<0 || cs->nbind>96 ||
        (cs->nbind && !cs->b) || !nx_rs_compute_logical(cs->spv,cs->nspv) ||
        (d->ind && ((d->ind&3) || !resolution_raw_span(d->ind,12,0)))) return 0;
    int support=0, sampled_scaled=0;
    for (int i=0;i<cs->nbind;i++) {
        const dmsv_bind *b=&cs->b[i];
        int native=resolution_native_binding(b,S.tex[5],S.img[5],1,DM_GAME_TEX_DYN_SLOTS,resolution_native_preflight,NULL);
        if (native) { if (native<0) return 0; continue; }
        if (b->count!=1 || b->samp==RS_UBO) return 0;
        if (b->kind==RK_SUPPORT || b->kind==RK_C1 || b->kind==RK_DRV) {
            if (b->desc!=RD_UBO) return 0;
            if (b->kind==RK_SUPPORT) support=1;
            continue;
        }
        if (b->kind==RK_CBUF || b->kind==RK_SBUF || b->kind==RK_UBO_PTR) {
            if (!resolution_preflight_buffer_binding(5,b)) return 0;
            continue;
        }
        int storage=b->kind==RK_IMG;
        if (!storage && b->kind!=RK_TEX) return 0;
        if (storage ? b->desc!=RD_STORAGE : b->desc!=RD_SAMPLED) return 0;
        if (b->reg<0 || b->reg>=(storage?32:256)) return 0;
        uint64_t h=storage?S.img[5][b->reg]:vk_tex_slot_handle(S.tex[5],S.img[5],(unsigned)b->reg);
        int tid=vk_host_tid(h);
        if (!tid) continue;
        const view_t *v=NULL; const tex_t *t=NULL;
        if (!vk_tex_by_id(tid,&v,&t) || !t || !t->pool ||
            t->d.target==NVN_TEXTURE_TARGET_BUFFER) return 0;
        unsigned slot=0,flags=0;
        int supported=!storage && b->dim==1 && !(b->flags&3) &&
            vk_shader_resolution_binding(cs,b->binding,&slot,&flags) &&
            slot!=NX_RS_REF_UNKNOWN && !(flags&(NX_RS_REF_UNSUPPORTED|NX_RS_REF_WRITES));
        nx_rs_draw_extent extent;
        int r=storage?vk_rs_preflight_view(t,v,supported,&extent):vk_rs_preflight_sampled_view(t,v,supported,&extent);
        if (r==2) return 0;
        sampled_scaled|=r==1;
    }
    return !sampled_scaled || (support && cs->refl_extra_len);
}
// Observation only. A dispatch matching the output extent is NOT proof of
// pixel-coordinate provenance or freedom from non-image side effects.
// Record a bounded set of candidates for later translator validation.
static void resolution_audit_compute_grid(const vkshader_t *cs,const p_dispatch *d) {
    if (!cs || !d || d->ind || d->x<=0 || d->y<=0 || d->z!=1 ||
        cs->nbind<=0 || cs->nbind>96 || !cs->b) return;
    static uint64_t seen[24]; static unsigned count;
    if (count>=sizeof seen/sizeof seen[0]) return;
    for (unsigned i=0;i<count;i++) if (seen[i]==cs->key) return;
    const tex_t *output=NULL;
    unsigned output_binding=0;
    for (int i=0;i<cs->nbind;i++) {
        const dmsv_bind *b=&cs->b[i];
        if (b->kind==RK_SUPPORT || b->kind==RK_C1 || b->kind==RK_DRV || b->kind==RK_CBUF ||
            b->kind==RK_TEX) continue;
        if (output || b->kind!=RK_IMG || b->desc!=RD_STORAGE || b->count!=1 ||
            b->dim!=1 || (b->flags&3) || b->reg<0 || b->reg>=32) return;
        output_binding=b->binding;
        int tid=vk_host_tid(S.img[5][b->reg]);
        const view_t *v=NULL;
        if (!tid || !vk_tex_by_id(tid,&v,&output) || !output || v ||
            output->d.target!=NVN_TEXTURE_TARGET_2D || output->d.levels!=1 ||
            output->d.samples>1) return;
    }
    if (!output || !nx_rs_compute_logical(cs->spv,cs->nspv)) return;
    uint32_t w=output->d.width,h=output->d.height;
    uint32_t groups[3]={(uint32_t)d->x,(uint32_t)d->y,(uint32_t)d->z},half[3];
    if ((w&1) || (h&1) || !nx_rs_compute_grid(groups,cs->local,w,h,w/2,h/2,half)) return;
    seen[count++]=cs->key;
    int fill_proof=cs->nbind==1 && nx_rs_compute_constant_fill(cs->spv,cs->nspv,output_binding,cs->local);
    VKLOG("[resolution-compute-grid] shader=%016llx image=%ux%u local=%ux%u logical_groups=%ux%u half_groups=%ux%u constant_fill_proof=%d audit_only=1",
          (unsigned long long)cs->key,w,h,cs->local[0],cs->local[1],groups[0],groups[1],half[0],half[1],fill_proof);
}
static VkPipeline compute_pipeline_lookup(vkshader_t *cs) {
    uint64_t ck[4] = {cs->key, g_num_um, g_num_im, g_num_r32};
    // Successful variants are never replaced or destroyed by prewarm.
    // Keep the exact four-word key; misses retain the shared ownership path.
    static __thread struct { uint64_t key[4]; VkPipeline p; } memo[64];
    unsigned slot = (unsigned)(nvn_hm_hash(ck, sizeof ck) >> 58);
    if (memo[slot].p && !memcmp(memo[slot].key, ck, sizeof ck)) return memo[slot].p;
    pthread_mutex_lock(&g_cpipe_mu);
    if (g_cpipe_warming && !memcmp(g_cpipe_warm_key, ck, sizeof ck)) {
        vk_prewarm_demand_begin(&g_prewarm_admission);
        uint64_t start = tick();
        do pthread_cond_wait(&g_cpipe_ready, &g_cpipe_mu);
        while (g_cpipe_warming && !memcmp(g_cpipe_warm_key, ck, sizeof ck));
        g_compute_wait_ns += tick() - start;
        vk_prewarm_demand_end(&g_prewarm_admission,tnow());
    }
    VkPipeline p = nvn_hm_get(&g_cpipes, ck);
    if (!p) {
        memcpy(g_cpipe_demand_key, ck, sizeof ck);
        g_cpipe_demand = 1;
        vk_prewarm_demand_begin(&g_prewarm_admission);
    }
    pthread_mutex_unlock(&g_cpipe_mu);
    if (!p) {
        uint64_t tb = tick();
        p = compute_build(cs, ck[1], ck[2], ck[3]);
        uint64_t elapsed = tick() - tb;
        vk_prewarm_demand_end(&g_prewarm_admission,tnow());
        g_compute_compile_ns += elapsed;
        record_demand_pipeline(elapsed);
        if (g_prof_on) g_prof_ns[7] += elapsed;
        int slow = elapsed >= 8000000;
        if (slow) {
            static unsigned reported;
            if (reported < 32) {
                reported++;
                VKLOG("compute first use: present %llu shader %016llx integer views %#llx/%#llx %.2f ms",
                      (unsigned long long)g_tex_frame, (unsigned long long)ck[0],
                      (unsigned long long)ck[1], (unsigned long long)ck[2], elapsed / 1e6);
            }
        }
        pthread_mutex_lock(&g_cpipe_mu);
        nvn_hm_put(&g_cpipes, ck, p);
        g_cpipe_demand = 0;
        pthread_mutex_unlock(&g_cpipe_mu);
        if (p != (void *)1) compute_record(ck, slow);
    }
    if (p && p != (void *)1) { memcpy(memo[slot].key, ck, sizeof ck); memo[slot].p = p; }
    return p;
}

// Bind state is command-buffer local. The graphics generation also changes
// on pass begin (driver workaround); private compute helpers invalidate it.
static struct {
    uint64_t gen, epoch;
    VkCommandBuffer cb;
    VkPipeline pipe;
    VkPipelineLayout layout;
    VkDescriptorSet set;
    uint32_t ndyn, dofs[96];
    int valid;
} g_compute_bind;
static void compute_bind_invalidate(void) { g_compute_bind.valid = 0; }
static void compute_bind(VkCommandBuffer cb, VkPipeline p, VkPipelineLayout layout, VkDescriptorSet set, uint32_t ndyn, const uint32_t *dofs) {
    if (ndyn > 96) {
        compute_bind_invalidate();
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, ndyn, dofs);
        return;
    }
    const int fresh = !g_compute_bind.valid || g_compute_bind.cb != cb ||
        g_compute_bind.gen != g_cmd_gen || g_compute_bind.epoch != g_set_epoch || g_x_nobc;
    const int pipe_changed = fresh || g_compute_bind.pipe != p;
    if (pipe_changed) vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    if (pipe_changed || g_compute_bind.layout != layout || g_compute_bind.set != set ||
        g_compute_bind.ndyn != ndyn || (ndyn && memcmp(g_compute_bind.dofs, dofs, ndyn * sizeof *dofs))) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, ndyn, dofs);
        if (ndyn) memcpy(g_compute_bind.dofs, dofs, ndyn * sizeof *dofs);
    }
    g_compute_bind.gen = g_cmd_gen; g_compute_bind.epoch = g_set_epoch;
    g_compute_bind.cb = cb; g_compute_bind.pipe = p; g_compute_bind.layout = layout;
    g_compute_bind.set = set; g_compute_bind.ndyn = ndyn; g_compute_bind.valid = 1;
}
static void dispatch(const p_dispatch *d) {
    g_compute_attempts++;
    vkshader_t *cs = S.sh[5];
    if (!cs) { g_compute_failed++; VKRED_ONCE(60, "dispatch with no compute shader in the bundle: skipped"); return; }
    // A direct dispatch with an empty grid executes no invocations. Avoid
    // ending the current pass or preparing descriptors solely for that grid.
    // Keep the existing path for diagnostic captures and scaled ownership.
    if (!d->ind && (!d->x || !d->y || !d->z) &&
        !g_rs_audit && !g_pd_state && !g_sc.usage && g_x_tracepass == -1 &&
        !crumbs_on() && !mdi_log_now() && !(g_rs_replay && vk_rs_cache_has_scaled())) return;
    // Preflight before CPU-decoded descriptors or indirect argument access.
    if (g_rs_replay && vk_rs_cache_has_scaled() && !resolution_preflight_compute(cs,d))
        resolution_restore_before_recording();
    shader_cpu_ready(cs, 5);
    if (vk_replay_failure()) return;
    VkBuffer src[3]; VkBufferCopy spans[3]; int nspans = 0;
    if (d->ind && !(nspans = dispatch_indirect_spans(d->ind, src, spans))) { g_compute_failed++; VKRED_ONCE(61, "indirect dispatch arguments are not a valid aligned memory pool range: %#llx", (unsigned long long)d->ind); return; }
    vk_end_pass_land();
    if (g_rs_audit) resolution_audit_compute_grid(cs,d);
    texel_snapshots(5, cs);
    VkCommandBuffer cb = vk_cmd();
    VkDescriptorSetLayout dsl[5] = {cs->dsl}; VkPipelineLayout layout = vk_pipeline_layout(dsl, 1);
    // the group counts before the descriptors: the driver segment stage_set builds carries them at c0 + 0x200 (drv_segment), as nvn_mtl.m's does. Set after it, every
    // dispatch read the previous one's: Link's Awakening's light culling (tile = workgroup y × c0[0x200] + workgroup x) ran after a 2x1x1 dispatch, so of its 30x17
    // tiles it wrote only 0-61. Indirect counts are copied on the GPU into a fresh c0 segment below
    g_dispatch[0] = (uint32_t)d->x; g_dispatch[1] = (uint32_t)d->y; g_dispatch[2] = (uint32_t)d->z;
    VkDescriptorBufferInfo indirect_c0 = {0};
    if (g_sc.usage) g_sc.storage_count = g_sc.uniform_count = 0;
    g_compute_image_count = 0;
    g_compute_image_overflow = 0;
    uint32_t dofs[96]; VkDescriptorSet set = stage_set(5, cs, dofs, d->ind ? &indirect_c0 : NULL);
    if (!set) { g_compute_failed++; return; }
    if (!vk_tex_bc_alias_flush(cb)) { g_compute_failed++; return; }
    VkPipeline p = compute_pipeline_lookup(cs);
    if (p == (void *)1) {
        g_compute_failed++;
        return;
    }
    if (g_sc.usage) surface_compute_uniforms(cb);
    g_vkst.dispatches++;
    vk_img_barrier_all(cb);
    compute_bind(cb, p, layout, set, (uint32_t)cs->ndyn, dofs);
    void vk_pass_ts(int end, uint32_t w, uint32_t h, uint32_t fmt, uint32_t draws); vk_pass_ts(0, 0, 0, 0, 0);   // DM_VK_PASS_TIMES: dispatches are timed as passes
    if (d->ind) {
        VkBuffer b = indirect_c0.buffer; VkDeviceSize o = indirect_c0.offset + 0x200;
        if (!b) vk_scratch(12, 4, &b, &o);   // the shader does not read c0; the dispatch still needs one contiguous GPU record
        for (int i = 0; i < nspans; i++) { spans[i].dstOffset += o; vkCmdCopyBuffer(cb, src[i], b, 1, &spans[i]); }
        // The copied counts occupy exactly 12 bytes of private submission scratch.
        VkBufferMemoryBarrier mb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, b, o, 12};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 0, NULL, 1, &mb, 0, NULL);
        vkCmdDispatchIndirect(cb, b, o);   // the same snapshot supplies both the dispatch and the shader's group counts
    }
    else vkCmdDispatch(cb, (uint32_t)d->x, (uint32_t)d->y, (uint32_t)d->z);
    const int may_write = d->ind || (d->x && d->y && d->z);
    if (may_write) compute_images_written();
    vk_pass_ts(1, (uint32_t)d->x, (uint32_t)d->y, PT_DISPATCH, (uint32_t)d->z);
    if (g_pd_state == 1 && g_pd_full) {
        if (may_write) surface_dispatch();
        if (g_sc.metadata_only) surface_alias_flush();
        else pass_dump_aliases();
    }
    if (!g_x_nodispbar) {
        // The full pre-dispatch barrier already orders descriptor preparation
        // and prior guest work. For direct dispatches without later image
        // copybacks or captures, the only new memory writes are shader writes.
        // Keep all destination stages and the execution dependency for WAR.
        if (!d->ind && !g_compute_image_count && !g_compute_image_overflow &&
            !g_pd_state && !g_sc.usage && !g_rs_audit && !g_rs_replay &&
            g_x_tracepass == -1 && !g_x_nobc) {
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                0, 1, &mb, 0, NULL, 0, NULL);
        } else vk_img_barrier_all(cb);
    }   // DM_VK_X_NODISPBAR=1: diagnostic override retains its previous behavior
    if (crumbs_on()) { crumb_t *c = crumb_cur(); if (c->n < 8) { c->k[c->n][0] = 0; c->k[c->n][1] = 0; c->k[c->n][2] = cs->key; c->n++; } crumb_mark(1); }
    if (g_x_tracepass == -2 || mdi_log_now()) {   // (DM_VK_TRACE_PASS=-2 lists the dispatches too, with their storage buffers: the addresses for a DM_CTL memdump)
        char sb[512]; int o = 0; for (int r = 0; r < 16 && o < (int)sizeof sb - 40; r++) if (S.ssbo[5][r].addr) o += snprintf(sb + o, sizeof sb - (size_t)o, " s%d %#llx+%#llx", r, (unsigned long long)S.ssbo[5][r].addr, (unsigned long long)S.ssbo[5][r].size);
        VKLOG("--- dispatch %016llx %dx%dx%d%s after pass %d;%s", (unsigned long long)cs->key, d->x, d->y, d->z, d->ind ? " (indirect)" : "", g_sub_pass - 1, o ? sb : " no storage buffers");
    }
}

// ---------------- copies and clears ----------------
static VkImageSubresourceLayers sub_of(vkimg_t *im, const view_t *v, int has_v, int z) {
    uint32_t lv = has_v && v->set_levels ? v->base_level : 0, ly = has_v && v->set_layers ? v->min_layer : 0;
    int layered = im->layers > 1;
    VkImageAspectFlags aspects = im->nvn_format == 0x31 ? VK_IMAGE_ASPECT_STENCIL_BIT : im->aspect;
    return (VkImageSubresourceLayers){aspects & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : (aspects & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT), lv, dm_transfer_layer(ly,z,layered), 1};
}
// A stencil-only NVN texture may use a combined Vulkan backing. Transfers
// must operate on the logical planes, not the extra backing depth plane.
static VkImageAspectFlags transfer_aspects(const vkimg_t *im) {
    return im->nvn_format == 0x31 ? VK_IMAGE_ASPECT_STENCIL_BIT : im->aspect;
}
static int copy_both_depth_stencil(const vkimg_t *s,const vkimg_t *d) {
    const VkImageAspectFlags both = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    return s->fmt == d->fmt && transfer_aspects(s) == both && transfer_aspects(d) == both;
}
int nvn_host_readable(uint64_t addr, uint64_t size);
static int plain_alias_region_kind(const vkimg_t *im, VkImageSubresourceLayers l, VkOffset3D o, VkExtent3D e) {
    if (!im || !im->plain_alias_layout.bpb || !im->pool || im->off < 0 || im->size <= 0 ||
        im->packaged || im->lin_mem || im->rs_backing || im->bc_of || im->bc_draw ||
        im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || im->levels != 1 || im->layers != 1 ||
        im->d != 1 || im->samples != 1 || im->layout != VK_IMAGE_LAYOUT_GENERAL ||
        l.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || l.mipLevel || l.baseArrayLayer || l.layerCount != 1 ||
        o.x < 0 || o.y < 0 || o.z || !e.width || !e.height || e.depth != 1 ||
        (uint32_t)o.x >= im->w || (uint32_t)o.y >= im->h ||
        e.width > im->w - (uint32_t)o.x || e.height > im->h - (uint32_t)o.y) return 0;
    return !o.x && !o.y && e.width == im->w && e.height == im->h ? 2 : 1;
}
static int plain_alias_buffer_source(const vkimg_t *im, const VkBufferImageCopy *r, uint64_t addr, VkBuffer b) {
    uint64_t row = r->bufferRowLength ? r->bufferRowLength : r->imageExtent.width;
    unsigned bpb = im->plain_alias_layout.bpb;
    if (!bpb || row < r->imageExtent.width || !r->imageExtent.height ||
        (r->bufferImageHeight && r->bufferImageHeight < r->imageExtent.height) ||
        r->bufferOffset % bpb || r->bufferOffset % 4 ||
        row > (UINT64_MAX - r->imageExtent.width) / (r->imageExtent.height > 1 ? r->imageExtent.height - 1 : 1)) return 0;
    uint64_t texels = row * (r->imageExtent.height - 1) + r->imageExtent.width;
    if (!texels || texels > UINT64_MAX / bpb) return 0;
    VkBuffer checked; VkDeviceSize off;
    return vk_buf_at(addr, texels * bpb, &checked, &off) && checked == b && off == r->bufferOffset;
}
static void plain_alias_certify_transfer(vkimg_t *im, int complete) {
    if (complete) { im->plain_alias_write = im->wseq; ++g_guest_clear_revision; }
    else if (im->novl) {
        // An integer transfer can feed an already cached compressed view,
        // even with plain-alias certification disabled. Revisit image memos
        // rather than eagerly copying every potentially unused alias.
        const vkfmt_t *f=vk_fmt(im->nvn_format);
        if (f && f->is_int && !f->compressed && !f->dec) ++g_guest_clear_revision;
    }
}
static void track_texture_readback(const vkimg_t *im,const vkfmt_t *f,
        const VkBufferImageCopy *r,uint64_t addr,uint64_t verified_span) {
    void vk_gpu_wrote(uint64_t a, uint64_t n);
    // copy_b2t already proved the actual color backing, full byte footprint,
    // alignment and mapped buffer identity before recording the command.
    // Reuse that evidence, including shared UNORM/sRGB backing. Keep the
    // depth/stencil paths conservative until device validation.
    if (verified_span && !f->dec && !f->depth && !f->stencil &&
        im->samples==1 && im->aspect==VK_IMAGE_ASPECT_COLOR_BIT &&
        r->imageSubresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT) {
        vk_gpu_wrote(addr,verified_span);
        return;
    }
    vkpool_t *p=vk_pool_of(addr,1);
    vk_gpu_wrote(addr,p ? p->hi-addr : 1);
    vk_readback_unknown();
}

// Actual Vulkan transfer element size, independent of a combined guest
// format's packed word size or a color family's logical view encoding.
static unsigned transfer_block_bytes(VkFormat host,VkFormat guest,VkImageAspectFlags aspect,unsigned bpb) {
    if (aspect==VK_IMAGE_ASPECT_COLOR_BIT) {
        if (host==guest ||
            (host==VK_FORMAT_R8G8B8A8_UNORM && guest==VK_FORMAT_R8G8B8A8_SRGB) ||
            (host==VK_FORMAT_B8G8R8A8_UNORM && guest==VK_FORMAT_B8G8R8A8_SRGB)) return bpb;
        return 0;
    }
    if (aspect==VK_IMAGE_ASPECT_DEPTH_BIT) {
        switch(host) {
        case VK_FORMAT_D16_UNORM: return 2;
        case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT:
        case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return 4;
        default: return 0;
        }
    }
    if (aspect==VK_IMAGE_ASPECT_STENCIL_BIT &&
        (host==VK_FORMAT_S8_UINT || host==VK_FORMAT_D24_UNORM_S8_UINT || host==VK_FORMAT_D32_SFLOAT_S8_UINT)) return 1;
    return 0;
}

static void copy_b2t(const p_copy_b2t *c, int to_texture) {
    vk_end_pass_land();
    const vkfmt_t *f = vk_fmt(c->tex->d.format);
    if (!f || c->r.width<=0 || c->r.height<0 || c->r.depth<0 || c->r.zoffset<0) return;
    uint32_t width = (uint32_t)c->r.width, height = c->r.height ? (uint32_t)c->r.height : 1;
    uint32_t depth = c->r.depth ? (uint32_t)c->r.depth : 1;
    size_t pitch = 0, slice = 0, span = 0, packed = 0, decoded = 0;
    if (f->dec) {
        if (!to_texture) {
            VKRED_ONCE(71, "copy of a BC texture decoded on the CPU into a buffer: skipped");
            return;
        }
        if (!f->bpb || !f->dbpp || S.row_stride<0 || S.image_stride<0 ||
            (uint64_t)S.row_stride>SIZE_MAX || (uint64_t)S.image_stride>SIZE_MAX) return;
        // Use the last block of the last slice for validation, leaving any
        // row and slice padding out of the actual CPU read.
        size_t row_bytes = ((width + 3u) / 4) * (size_t)f->bpb;
        size_t rows = (height + 3u) / 4;
        pitch = S.row_stride > 0 ? (size_t)S.row_stride : row_bytes;
        if (pitch < row_bytes || pitch > SIZE_MAX / rows) return;
        packed = pitch * rows;
        span = packed - pitch + row_bytes;
        slice = S.image_stride > 0 ? (size_t)S.image_stride : packed;
        if (slice < span || (depth - 1) > (SIZE_MAX - span) / slice ||
            width > SIZE_MAX / f->dbpp / height / depth) return;
        size_t source_bytes = slice * (depth - 1) + span;
        vkpool_t *pool = vk_pool_of(c->src, 1);
        if (!pool || c->src >= pool->end || source_bytes > pool->end - c->src ||
            !nvn_host_readable(c->src, source_bytes)) {
            VKRED_ONCE(178, "compressed buffer copy source is outside mapped pool storage");
            return;
        }
        decoded = (size_t)width * height * f->dbpp;
        // This may cut the current submission. Do it before keeping its
        // command buffer or allocating transfer scratch from its arena.
        cpu_ready(c->src, source_bytes);
        if (vk_replay_failure()) return;
    }
    vkimg_t *im = vk_tex(c->tex);
    if (!im) return;
    // These commands address live guest GPU buffers, so CPU upload conversion
    // cannot be used. A direct transfer would interpret packed NVN words as float.
    if (c->tex->d.format == 0x35 && im->fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) {
        VKRED_ONCE(127, "packed NVN D24S8 GPU buffer transfer needs format conversion: skipped");
        return;
    }
    unsigned bw = f->bw ? f->bw : 1, bh = f->bh ? f->bh : 1;
    int layered = im->layers > 1;
    VkBufferImageCopy r = {0, 0, 0, sub_of(im, &c->view, c->has_view, c->r.zoffset), {c->r.xoffset, c->r.yoffset, layered ? 0 : c->r.zoffset},
                           {width,height,layered ? 1 : depth}};
    if (layered) r.imageSubresource.layerCount=depth;
    VkImageSubresourceLayers l=r.imageSubresource;
    if (im->samples!=1 || !dm_transfer_subresource(im->levels,im->layers,l.mipLevel,l.baseArrayLayer,l.layerCount)) {
        VKRED_ONCE(70, "invalid buffer texture copy subresource or samples"); return;
    }
    uint32_t mw=vk_view_mip_extent(im->w,l.mipLevel),mh=vk_view_mip_extent(im->h,l.mipLevel);
    uint32_t md=vk_view_mip_extent(im->d,l.mipLevel);
    if (!dm_transfer_axis(mw,r.imageOffset.x,width) || !dm_transfer_axis(mh,r.imageOffset.y,height) ||
        !dm_transfer_axis(md,r.imageOffset.z,r.imageExtent.depth)) {
        VKRED_ONCE(70, "buffer texture copy outside image"); return;
    }
    // Validate the actual GPU footprint even when the logical format is
    // sRGB over UNORM storage or a single plane of a combined depth image.
    // Preserve the existing guest-stride interpretation for packed depth
    // formats; this is bounds validation, not packed depth conversion.
    uint64_t bytes=1;
    unsigned alignment=1;
    if (!f->dec) {
        unsigned block=transfer_block_bytes(im->fmt,f->vk,l.aspectMask,f->bpb);
        int color=l.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT;
        if (!color) bw=bh=1;
        unsigned stride_bytes=f->bpb>block?f->bpb:block;
        if (!block || !dm_transfer_pitch(width,bw,bh,stride_bytes,S.row_stride,S.image_stride,&r.bufferRowLength,&r.bufferImageHeight) ||
            (uint32_t)r.imageOffset.x%bw || (uint32_t)r.imageOffset.y%bh ||
            (width%bw && width!=mw-(uint32_t)r.imageOffset.x) ||
            (height%bh && height!=mh-(uint32_t)r.imageOffset.y) ||
            (r.bufferRowLength && (uint64_t)(r.bufferRowLength/bw)*block>INT32_MAX)) {
            VKRED_ONCE(70, "invalid texture block geometry, format or buffer pitch"); return;
        }
        bytes=dm_readback_span(width,height,r.imageExtent.depth,l.layerCount,r.bufferRowLength,r.bufferImageHeight,bw,bh,block);
        if (!bytes) { VKRED_ONCE(70, "invalid texture buffer footprint"); return; }
        alignment=color?block:4;
    }
    VkBuffer b; VkDeviceSize o;
    if (!vk_buf_at(c->src,bytes,&b,&o) || o%alignment) {
        VKRED_ONCE(70, "buffer of a buffer ↔ texture copy outside the memory pools or misaligned"); return;
    }
    r.bufferOffset=o;
    VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, im); vk_img_barrier_all(cb);
    if (g_pd_state == 1 && g_pd_full)
        surface_transfer(im, r.imageSubresource, to_texture ? "buffer-copy-destination" : "buffer-copy-source", "requested");
    if (f->dec) {
        // Synchronous decode consumes each stripe before reuse. Only the
        // decoded pixels belong to the submission and outlive this call.
        static _Thread_local uint8_t stripe[65536];
        size_t tight = ((width + 3u) / 4) * (size_t)f->bpb;
        size_t batch = sizeof stripe / tight;
        uint8_t *blocks = batch ? stripe : malloc(tight);
        if (!blocks) { VKRED_ONCE(179, "cannot allocate compressed block row"); return; }
        if (!batch) batch = 1;
        uint8_t *pixels = vk_scratch_try(decoded * depth, 16, &b, &r.bufferOffset);
        if (!pixels) {
            if (blocks != stripe) free(blocks);
            VKRED_ONCE(179, "cannot allocate decoded buffer copy scratch"); return;
        }
        for (uint32_t z = 0; z < depth; z++) {
            for (uint32_t y = 0; y < height;) {
                uint32_t h = height - y;
                if (h > batch * 4) h = (uint32_t)(batch * 4);
                size_t rows = (h + 3u) / 4;
                uint64_t addr = c->src + z * slice + (y / 4) * pitch;
                if (pitch == tight) vk_ubd_read(addr, rows * tight, blocks);
                else for (size_t i = 0; i < rows; ++i)
                    vk_ubd_read(addr + i * pitch, tight, blocks + i * tight);
                vk_bc_decode(f, blocks, tight, width, h, 1,
                             pixels + z * decoded + (size_t)y * width * f->dbpp);
                y += h;
            }
        }
        if (blocks != stripe) free(blocks);
        r.bufferRowLength = 0;
        r.bufferImageHeight = 0;
    }
    if (g_watch_off >= 0) { char w[96]; snprintf(w, sizeof w, "buffer copy %s (buffer %#llx, %dx%d)", to_texture ? "destination" : "source", (unsigned long long)c->src, c->r.width, c->r.height); vk_watch(im, w); }
    int alias_kind = plain_alias_region_kind(im, r.imageSubresource, r.imageOffset, r.imageExtent);
    if ((!to_texture || alias_kind == 1) && !vk_tex_plain_alias_sync(cb, im)) return;
    int alias_complete = to_texture && alias_kind && !f->dec &&
        c->r.width > 0 && c->r.height >= 0 && c->r.depth >= 0 &&
        (S.row_stride <= 0 || (f->bpb && !(S.row_stride % f->bpb))) &&
        plain_alias_buffer_source(im, &r, c->src, b) &&
        (alias_kind == 2 || vk_tex_plain_alias_compute_base(im));
    if (to_texture) {
        vkCmdCopyBufferToImage(cb, b, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        vk_tex_mark_written(im);
        plain_alias_certify_transfer(im, alias_complete);
    }
    else { vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r);
        track_texture_readback(im,f,&r,c->src,bytes); }
    vk_img_barrier_all(cb);
}
// Scaled copies of depth and stencil: Adreno blits no depth-stencil format (Pokémon Legends: Arceus copies its 1920x1080 D24S8 depth to a 480x270 one, which stayed unwritten), so each
// aspect goes image → buffer, through dm/android/shaders/depthscale.comp (the nearest texel), buffer → image. Two device buffers kept from copy to copy, grown when a region needs more
#include "depthscale_comp.spv.h"
static struct { VkPipeline p; VkPipelineLayout pl; VkDescriptorSetLayout dl; VkBuffer b[2]; VkDeviceMemory m[2]; VkDeviceSize n[2]; VkDescriptorSet set; uint64_t set_epoch; int bad; } g_dsc;
static int dsc_init(void) {
    if (g_dsc.p || g_dsc.bad) return !g_dsc.bad;
    VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, lb};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 24};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof depthscale_comp_spv, depthscale_comp_spv}; VkShaderModule sm = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_dsc.dl) || vkCreateShaderModule(V.dev, &mi, NULL, &sm)) { g_dsc.bad = 1; return 0; }
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_dsc.dl, 1, &pr};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", NULL}};
    if (vkCreatePipelineLayout(V.dev, &pli, NULL, &g_dsc.pl) || (ci.layout = g_dsc.pl, vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_dsc.p))) g_dsc.bad = 1;
    vkDestroyShaderModule(V.dev, sm, NULL);
    if (g_dsc.bad) VKLOG("[RED] the scaled depth copy's compute pipeline could not be made");
    else {
        void vk_dsl_register(VkDescriptorSetLayout,const VkDescriptorSetLayoutBinding *,uint32_t);
        vk_dsl_register(g_dsc.dl,lb,2);
    }
    return !g_dsc.bad;
}
static int dsc_buf(int i, VkDeviceSize n) {   // buffer i holds at least n bytes
    if (!n) return 0;
    if (g_dsc.n[i] >= n) return 1;
    if (n>UINT64_MAX-n/2) return 0;
    n = n < (1u << 20) ? 1u << 20 : n + n / 2;
    VkBuffer b=VK_NULL_HANDLE; VkDeviceMemory m=VK_NULL_HANDLE;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(V.dev, &bi, NULL, &b)!=VK_SUCCESS) return 0;
    VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, b, &rq);
    uint32_t type=vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type==UINT32_MAX) goto fail_buffer;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, type};
    if (vkAllocateMemory(V.dev, &ai, NULL, &m)!=VK_SUCCESS) goto fail_buffer;
    if (vkBindBufferMemory(V.dev,b,m,0)!=VK_SUCCESS) {
        vkDestroyBuffer(V.dev,b,NULL); vkFreeMemory(V.dev,m,NULL); return 0;
    }
    // Only a successfully bound replacement can supersede the previous
    // buffer and descriptor. Its prior GPU users retain deferred ownership.
    if (g_dsc.b[i]) vk_defer_free_buffer(g_dsc.b[i], g_dsc.m[i]);
    g_dsc.b[i]=b; g_dsc.m[i]=m; g_dsc.n[i]=n; g_dsc.set=VK_NULL_HANDLE;
    return 1;
fail_buffer:
    vkDestroyBuffer(V.dev,b,NULL);
    return 0;
}
static int dsc_set_ready(uint64_t limit) {
    if (g_dsc.set && g_dsc.set_epoch==g_set_epoch) return 1;
    g_dsc.set=vk_alloc_set(g_dsc.dl);
    if (!g_dsc.set) return 0;
    VkDescriptorBufferInfo bi[2] = {{g_dsc.b[0], 0, g_dsc.n[0]<limit?g_dsc.n[0]:limit},
                                      {g_dsc.b[1], 0, g_dsc.n[1]<limit?g_dsc.n[1]:limit}};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_dsc.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[0], NULL},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_dsc.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[1], NULL}};
    vkUpdateDescriptorSets(V.dev, 2, w, 0, NULL);
    g_dsc.set_epoch=g_set_epoch;
    return 1;
}
// Only private depthscale scratch is shared between these internal stages.
// Retain the full barriers before entering and after each image write.
static void depth_scale_barrier(VkCommandBuffer cb, VkBuffer buffer, int to_compute) {
    VkBufferMemoryBarrier b = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, NULL,
        to_compute ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT,
        to_compute ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, buffer, 0, VK_WHOLE_SIZE};
    vkCmdPipelineBarrier(cb,
        to_compute ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        to_compute ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 1, &b, 0, NULL);
}
// A packed color plane can lack BLIT_DST even when renderable. Use the
// same exact nearest word mapping as the depth path, with both directions
// reserved before opening the pass. No allocation is permitted at STORE.
static int rs_scene_transfer_prepare(const nx_rs_raster *r) {
    uint64_t pixels=(uint64_t)r->lw*r->lh, physical=(uint64_t)r->pw*r->ph;
    uint64_t size=4*(physical>pixels?physical:pixels);
    uint64_t limit=V.props.limits.maxStorageBufferRange;
    return size && size<=limit && size<=UINT32_MAX &&
        2ull*r->lw*r->pw<=UINT32_MAX && 2ull*r->lh*r->ph<=UINT32_MAX &&
        dsc_init() && dsc_buf(0,size) && dsc_buf(1,size) && dsc_set_ready(limit);
}
static void rs_scene_transfer(VkCommandBuffer cb,VkImage src,VkImage dst,
                              VkImageAspectFlags aspect,VkOffset3D from,VkOffset3D to,unsigned bytes) {
    VkBufferImageCopy copy={0,0,0,{aspect,0,0,1},{0,0,0},{from.x,from.y,1}};
    vkCmdCopyImageToBuffer(cb,src,VK_IMAGE_LAYOUT_GENERAL,g_dsc.b[0],1,&copy);
    depth_scale_barrier(cb,g_dsc.b[0],1);
    uint32_t pc[6]={from.x,from.y,to.x,to.y,bytes,0};
    uint32_t groups=(uint32_t)(((uint64_t)to.x*to.y*bytes+255)/256);
    uint32_t gx=groups<65535?groups:65535;
    compute_bind_invalidate();
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,g_dsc.p);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,g_dsc.pl,0,1,&g_dsc.set,0,NULL);
    vkCmdPushConstants(cb,g_dsc.pl,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof pc,pc);
    vkCmdDispatch(cb,gx,(groups+gx-1)/gx,1);
    depth_scale_barrier(cb,g_dsc.b[1],0);
    copy.imageExtent=(VkExtent3D){to.x,to.y,1};
    vkCmdCopyBufferToImage(cb,g_dsc.b[1],dst,VK_IMAGE_LAYOUT_GENERAL,1,&copy);
    vk_img_barrier_all(cb);
}
static int depth_scale(VkCommandBuffer cb, vkimg_t *s, vkimg_t *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, const p_copy_t2t *k) {   // 1: copied
    VkImageAspectFlags aspects=transfer_aspects(s);
    if (s->fmt != d->fmt || !(aspects & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) ||
        aspects != transfer_aspects(d) || s->samples != 1 || d->samples != 1 ||
        s->d != 1 || d->d != 1 || ss.layerCount != 1 || ds.layerCount != 1 ||
        k->sr.depth > 1 || k->dr.depth > 1 ||
        k->sr.width <= 0 || k->sr.height <= 0 || k->dr.width <= 0 || k->dr.height <= 0) return 0;
    uint32_t sw = (uint32_t)k->sr.width, sh = (uint32_t)k->sr.height, dw = (uint32_t)k->dr.width, dh = (uint32_t)k->dr.height;
    // The shader uses 32-bit pixel indices and exact integer center mapping.
    // Bound products before any recording, including rounded dispatch lanes.
    uint64_t sn=(uint64_t)sw*sh,dn=(uint64_t)dw*dh;
    uint32_t maxbytes=(aspects&VK_IMAGE_ASPECT_DEPTH_BIT)?(s->fmt==VK_FORMAT_D16_UNORM?2:4):1;
    uint64_t limit=V.props.limits.maxStorageBufferRange;
    if (sn>UINT32_MAX/4u || dn>UINT32_MAX/4u ||
        (2ull*dw-1)*sw>UINT32_MAX || (2ull*dh-1)*sh>UINT32_MAX ||
        ((sn*maxbytes+3)&~3ull)>limit || ((dn*maxbytes+3)&~3ull)>limit ||
        !dsc_init()) return 0;
    // Reserve the largest plane once, before any image writes. Both planes
    // reuse the same descriptor and no later allocation can interrupt them.
    if (!dsc_buf(0,(sn*maxbytes+3)&~3ull) || !dsc_buf(1,(dn*maxbytes+3)&~3ull) ||
        !dsc_set_ready(limit)) return 0;
    for (int a = 0; a < 2; a++) {
        VkImageAspectFlags as = a ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT; if (!(aspects & as)) continue;
        uint32_t bytes = a ? 1 : maxbytes;
        VkImageSubresourceLayers sl = ss, dl = ds; sl.aspectMask = as; dl.aspectMask = as;
        VkBufferImageCopy r = {0, 0, 0, sl, {k->sr.xoffset, k->sr.yoffset, 0}, {sw, sh, 1}};
        vkCmdCopyImageToBuffer(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, g_dsc.b[0], 1, &r); depth_scale_barrier(cb, g_dsc.b[0], 1);
        // NVN copy flags 4/8 mirror destination X/Y, matching native blits.
        uint32_t pc[6] = {sw, sh, dw, dh, bytes, k->flags&12u};
        uint32_t n=(uint32_t)((dn*bytes+3)/4), groups=(n+63)/64;
        uint32_t gx=groups<65535?groups:65535,gy=(groups+gx-1)/gx;
        compute_bind_invalidate();
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsc.p);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsc.pl, 0, 1, &g_dsc.set, 0, NULL);
        vkCmdPushConstants(cb, g_dsc.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        vkCmdDispatch(cb, gx, gy, 1); depth_scale_barrier(cb, g_dsc.b[1], 0);
        VkBufferImageCopy w = {0, 0, 0, dl, {k->dr.xoffset, k->dr.yoffset, 0}, {dw, dh, 1}};
        vkCmdCopyBufferToImage(cb, g_dsc.b[1], d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &w); vk_img_barrier_all(cb);
    }
    S.bound_pipe = VK_NULL_HANDLE;   // the compute pipeline took the bind point the replay's dispatches use
    vk_tex_mark_written(d);
    return 1;
}
// Whole-image logical-format blits; adapted from shirai91/nx2android
// 76c3d247b737 (MIT; NOTICE.md). Reuse the existing rotated-copy shaders
// with an identity or mirrored UV transform. Opt-in until device A/B
// confirms the same pixels as the staged transfer path.
#include "gfx_vk_direct_blit.h"
#include "rot_vert.spv.h"
#include "rot_frag.spv.h"
static struct {
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkShaderModule vs,fs;
    VkSampler sampler[2];
    VkFormat fmt[4]; VkPipeline pipeline[4];
    unsigned n;
    int bad;
} g_direct_blit;
static VkPipeline direct_blit_pipeline(VkFormat fmt) {
    for (unsigned i=0;i<g_direct_blit.n;i++)
        if (g_direct_blit.fmt[i]==fmt) return g_direct_blit.pipeline[i];
    if (g_direct_blit.bad || g_direct_blit.n>=4 || !V.has_dynrender) return VK_NULL_HANDLE;
    if (!g_direct_blit.layout) {
        VkDescriptorSetLayoutBinding b={0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,NULL};
        VkDescriptorSetLayoutCreateInfo di={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,NULL,0,1,&b};
        VkResult r=vkCreateDescriptorSetLayout(V.dev,&di,NULL,&g_direct_blit.dsl);
        VkPushConstantRange push={VK_SHADER_STAGE_VERTEX_BIT,0,6*sizeof(float)};
        VkPipelineLayoutCreateInfo li={VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,NULL,0,1,&g_direct_blit.dsl,1,&push};
        if (!r) {
            void vk_dsl_register(VkDescriptorSetLayout,const VkDescriptorSetLayoutBinding *,uint32_t);
            vk_dsl_register(g_direct_blit.dsl,&b,1);
            r=vkCreatePipelineLayout(V.dev,&li,NULL,&g_direct_blit.layout);
        }
        VkShaderModuleCreateInfo vi={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,NULL,0,sizeof rot_vert_spv,rot_vert_spv};
        VkShaderModuleCreateInfo fi={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,NULL,0,sizeof rot_frag_spv,rot_frag_spv};
        if (!r) r=vkCreateShaderModule(V.dev,&vi,NULL,&g_direct_blit.vs);
        if (!r) r=vkCreateShaderModule(V.dev,&fi,NULL,&g_direct_blit.fs);
        for (unsigned i=0;i<2&&!r;i++) {
            VkFilter filter=i?VK_FILTER_LINEAR:VK_FILTER_NEAREST;
            VkSamplerCreateInfo si={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter=filter,.minFilter=filter,.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST,
                .addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
            r=vkCreateSampler(V.dev,&si,NULL,&g_direct_blit.sampler[i]);
        }
        if (r) {g_direct_blit.bad=1;return VK_NULL_HANDLE;}
    }
    VkPipelineShaderStageCreateInfo ss[2]={{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,NULL,0,VK_SHADER_STAGE_VERTEX_BIT,g_direct_blit.vs,"main",NULL},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,NULL,0,VK_SHADER_STAGE_FRAGMENT_BIT,g_direct_blit.fs,"main",NULL}};
    VkPipelineVertexInputStateCreateInfo vin={VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia={VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,NULL,0,VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,0};
    VkPipelineViewportStateCreateInfo vs={VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,NULL,0,1,NULL,1,NULL};
    VkPipelineRasterizationStateCreateInfo rs={VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,NULL,0,0,0,VK_POLYGON_MODE_FILL,VK_CULL_MODE_NONE,VK_FRONT_FACE_COUNTER_CLOCKWISE,0,0,0,0,1.0f};
    VkPipelineMultisampleStateCreateInfo ms={VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,NULL,0,VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds={VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState ca={.colorWriteMask=15};
    VkPipelineColorBlendStateCreateInfo cb={VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,NULL,0,0,0,1,&ca,{0,0,0,0}};
    VkDynamicState dyn[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy={VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,NULL,0,2,dyn};
    VkPipelineRenderingCreateInfo ri={VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,NULL,0,1,&fmt};
    VkGraphicsPipelineCreateInfo ci={VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,&ri,0,2,ss,&vin,&ia,NULL,&vs,&rs,&ms,&ds,&cb,&dy,g_direct_blit.layout,VK_NULL_HANDLE,0,VK_NULL_HANDLE,-1};
    VkPipeline p=VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(V.dev,V.pcache,1,&ci,NULL,&p)!=VK_SUCCESS) {
        if (p) vkDestroyPipeline(V.dev,p,NULL);
        p=VK_NULL_HANDLE;
    }
    vk_pipeline_cache_changed();
    unsigned i=g_direct_blit.n++;
    g_direct_blit.fmt[i]=fmt;g_direct_blit.pipeline[i]=p;
    return p;
}
static int direct_format_blit(VkCommandBuffer cb,vkimg_t *s,vkimg_t *d,
        const vkfmt_t *sf,const vkfmt_t *df,const p_copy_t2t *c) {
    static int enabled=-1;
    if (enabled<0) {const char *e=getenv("DM_VK_BLIT_DRAW");enabled=e&&atoi(e)==1;}
    if (!enabled || !V.has_dynrender || !vk_direct_blit_admit(s,d,sf,df,c)) return 0;
    VkFormatProperties sp=format_properties_cached(vkGetPhysicalDeviceFormatProperties,V.pd,sf->vk);
    VkFormatProperties dp=format_properties_cached(vkGetPhysicalDeviceFormatProperties,V.pd,df->vk);
    VkFormatFeatureFlags need=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    int linear=!!(c->flags&1);
    if (linear) need|=VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((sp.optimalTilingFeatures&need)!=need ||
        !(dp.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) return 0;
    VkImageView sv=vk_img_exact_color_view(s,sf->vk,0),dv=vk_img_exact_color_view(d,df->vk,1);
    if (!sv || !dv) return 0;
    VkPipeline p=direct_blit_pipeline(df->vk);
    if (!p) return 0;
    VkDescriptorSet set=vk_alloc_set(g_direct_blit.dsl);
    if (!set) return 0;
    VkDescriptorImageInfo image={g_direct_blit.sampler[linear],sv,VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,set,0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&image};
    vkUpdateDescriptorSets(V.dev,1,&write,0,NULL);
    VkRect2D area={{0,0},{d->w,d->h}};
    VkRenderingAttachmentInfo ca={VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,NULL,dv,VK_IMAGE_LAYOUT_GENERAL,
        VK_RESOLVE_MODE_NONE,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED,VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri={VK_STRUCTURE_TYPE_RENDERING_INFO,NULL,0,area,1,0,1,&ca,NULL,NULL};
    const int mx=!!(c->flags&4),my=!!(c->flags&8);
    float transform[6]={mx?-1.f:1.f,0,0,my?-1.f:1.f,(float)mx,(float)my};
    VkViewport vp={0,0,(float)d->w,(float)d->h,0,1};
    vkCmdBeginRendering(cb,&ri);
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,p);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,g_direct_blit.layout,0,1,&set,0,NULL);
    vkCmdSetViewport(cb,0,1,&vp);vkCmdSetScissor(cb,0,1,&area);
    vkCmdPushConstants(cb,g_direct_blit.layout,VK_SHADER_STAGE_VERTEX_BIT,0,sizeof transform,transform);
    vkCmdDraw(cb,3,1,0,0);vkCmdEndRendering(cb);
    S.bound_pipe=VK_NULL_HANDLE;g_bc_stale=1;
    return 1;
}
// Standalone color clear: retain the guest's rectangle and channel mask.
// The cached exact-format attachment view keeps sRGB conversion in the
// attachment operation instead of encoding the clear value twice.
static int clear_tex_region(VkCommandBuffer cb,vkimg_t *im,VkFormat fmt,
        VkImageSubresourceRange rg,VkRect2D rect,uint32_t w,uint32_t h,
        unsigned mask,VkClearColorValue value) {
    if (!V.has_dynrender || im->rs_backing || im->bc_of || im->lin_mem) return 0;
    int split=0;
    VkPipeline pipe=VK_NULL_HANDLE;
    if (mask!=15) {
        if (rg.layerCount==1) pipe=mc_pipeline_for(0,mask,0,fmt,im->samples);
        else {
            if (V.has_vertex_layer) pipe=mc_pipeline_for(0,mask,1,fmt,im->samples);
            if (!pipe && V.has_gs) pipe=mc_pipeline_for(0,mask,2,fmt,im->samples);
        }
        if (!pipe && rg.layerCount>1) {
            // A device without vertex-layer output or geometry shaders
            // can draw the same mask into one attachment view per slice.
            pipe=mc_pipeline_for(0,mask,0,fmt,im->samples);
            split=1;
        }
        if (!pipe) return 0;
    }
    unsigned passes=split?rg.layerCount:1, layers=split?1:rg.layerCount;
    VkImageView local[8], *views=passes<=8?local:calloc(passes,sizeof *views);
    if (!views) return 0;
    // Resolve every view before the first write. Cache ownership stays
    // with the image, including on a failed preflight.
    for (unsigned i=0;i<passes;++i) {
        views[i]=vk_img_exact_color_view_range(im,fmt,1,rg.baseMipLevel,rg.baseArrayLayer+i,layers);
        if (!views[i]) goto failed;
    }
    if (!vk_tex_plain_alias_sync(cb,im)) goto failed;
    for (unsigned i=0;i<passes;++i) {
        VkRenderingAttachmentInfo ca={VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,NULL,views[i],VK_IMAGE_LAYOUT_GENERAL,
            VK_RESOLVE_MODE_NONE,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED,
            mask==15?VK_ATTACHMENT_LOAD_OP_CLEAR:VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,{.color=value}};
        VkRenderingInfo ri={VK_STRUCTURE_TYPE_RENDERING_INFO,NULL,0,rect,layers,0,1,&ca,NULL,NULL};
        vkCmdBeginRendering(cb,&ri);
        if (pipe) {
            VkViewport vp={0,0,(float)w,(float)h,0,1};
            vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe);
            vkCmdSetViewport(cb,0,1,&vp);vkCmdSetScissor(cb,0,1,&rect);
            vkCmdPushConstants(cb,g_mc.pl,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof value,&value);
            vkCmdDraw(cb,3,layers,0,0);
            S.bound_pipe=VK_NULL_HANDLE;g_bc_stale=1;
        }
        vkCmdEndRendering(cb);
    }
    if (views!=local) free(views);
    return 1;
failed:
    if (views!=local) free(views);
    return 0;
}
// Depth/stencil rectangle: use attachment load clears with the requested
// aspect(s), preserving the other plane and all pixels outside renderArea.
static int clear_tex_depth_region(VkCommandBuffer cb,vkimg_t *im,
        VkImageSubresourceRange rg,VkRect2D rect,VkClearDepthStencilValue value) {
    if (!V.has_dynrender || im->rs_backing || im->bc_of || im->lin_mem) return 0;
    VkImageView view=vk_img_exact_depth_view_range(im,rg.baseMipLevel,rg.baseArrayLayer,rg.layerCount);
    if (!view) return 0;
    VkRenderingAttachmentInfo ca={VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,NULL,view,VK_IMAGE_LAYOUT_GENERAL,
        VK_RESOLVE_MODE_NONE,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED,VK_ATTACHMENT_LOAD_OP_CLEAR,
        VK_ATTACHMENT_STORE_OP_STORE,{.depthStencil=value}};
    VkRenderingInfo ri={VK_STRUCTURE_TYPE_RENDERING_INFO,NULL,0,rect,rg.layerCount,0,0,NULL,
        rg.aspectMask&VK_IMAGE_ASPECT_DEPTH_BIT?&ca:NULL,
        rg.aspectMask&VK_IMAGE_ASPECT_STENCIL_BIT?&ca:NULL};
    vkCmdBeginRendering(cb,&ri);
    vkCmdEndRendering(cb);
    return 1;
}
enum { CF_MIRROR_X = 4, CF_MIRROR_Y = 8, CF_MIRROR_Z = 16 };   // NVNcopyFlags (copy_t2t)
// Transfer commands interpret image formats, not views. Family images are UNORM,
// so an sRGB resolve/blit needs a temporary image in the texture's logical format.
// Copying bytes into/out of it preserves encoding; reuse only retired images.
// Replay-thread-owned cache of private, individually allocated transfer images.
// Cross-submission reuse requires GPU execution completion; destruction
// still requires full host retirement. Within the
// same submission only a fully recorded, released copy can reuse an entry.
#define TRANSFER_CACHE_CAP (16ull<<20)
static struct {
    VkImage image; VkDeviceMemory memory;
    VkFormat format; uint32_t width,height;
    uint64_t bytes,fence;
    int released; // last recorded use ended at the copy's publication barrier
} transfer_cache[4];
static uint64_t transfer_cache_bytes;
static uint64_t transfer_cache_limit(uint64_t cap) {
    return cap<TRANSFER_CACHE_CAP?cap:TRANSFER_CACHE_CAP;
}
static VkImage transfer_cache_take(VkFormat fmt,uint32_t w,uint32_t h,
        uint64_t fence,uint64_t done,uint64_t cap) {
    if (!fence || done>=fence) return VK_NULL_HANDLE;
    for (unsigned i=0;i<sizeof transfer_cache/sizeof *transfer_cache;i++) {
        if (!transfer_cache[i].image || (transfer_cache[i].fence>done &&
                (transfer_cache[i].fence!=fence || !transfer_cache[i].released)) ||
            transfer_cache[i].format!=fmt || transfer_cache[i].width!=w || transfer_cache[i].height!=h) continue;
        // The pressure cap limits retention across submissions, not
        // reuse of an already allocated temporary within this submission.
        if (transfer_cache[i].fence!=fence && transfer_cache_bytes>transfer_cache_limit(cap)) continue;
        transfer_cache[i].fence=fence;
        transfer_cache[i].released=0;
        return transfer_cache[i].image;
    }
    return VK_NULL_HANDLE;
}
// Private, individually allocated transfer images have no guest copyback
// or host query consumers. Only the replay owner re-records their use.
static VkImage transfer_cache_acquire(VkFormat fmt,uint32_t w,uint32_t h,
        uint64_t fence,uint64_t cap) {
    return transfer_cache_take(fmt,w,h,fence,vk_gpu_execution_done(),cap);
}
static int transfer_cache_keep(VkImage image,VkDeviceMemory memory,VkFormat fmt,
        uint32_t w,uint32_t h,uint64_t bytes,uint64_t fence) {
    // The allocation already exists and must survive its GPU use. Keep a
    // bounded same-submission reservation even when idle retention is zero.
    uint64_t limit=TRANSFER_CACHE_CAP;
    if (!image || !memory || !fence || !bytes || bytes>limit || transfer_cache_bytes>limit-bytes) return 0;
    for (unsigned i=0;i<sizeof transfer_cache/sizeof *transfer_cache;i++) {
        if (transfer_cache[i].image) continue;
        transfer_cache[i].image=image; transfer_cache[i].memory=memory;
        transfer_cache[i].format=fmt; transfer_cache[i].width=w; transfer_cache[i].height=h;
        transfer_cache[i].bytes=bytes; transfer_cache[i].fence=fence;
        transfer_cache_bytes+=bytes;
        return 1;
    }
    return 0;
}
// Only called after the complete copy sequence and its full guest barrier.
// An abandoned copy keeps its reservation until retirement; the source
// and destination temporaries of one blit can never alias.
static void transfer_cache_release(VkImage image,uint64_t fence) {
    if (!image || !fence) return;
    for (unsigned i=0;i<sizeof transfer_cache/sizeof *transfer_cache;i++)
        if (transfer_cache[i].image==image && transfer_cache[i].fence==fence)
            transfer_cache[i].released=1;
}
static void transfer_image_trim(void) {
    if (!transfer_cache_bytes) return;
    dm_fg_pressure_report pressure=vk_fg_pressure_snapshot();
    uint64_t cap=transfer_cache_limit(pressure.fresh?pressure.down_cap:0);
    uint64_t done=vk_fence_done(),fence=mtl_last_fence()+1;
    for (unsigned i=0;i<sizeof transfer_cache/sizeof *transfer_cache;i++) {
        if (!transfer_cache[i].image || transfer_cache[i].fence>done) continue;
        if (transfer_cache_bytes<=cap && (fence<=transfer_cache[i].fence || fence-transfer_cache[i].fence<=120)) continue;
        vkDestroyImage(V.dev,transfer_cache[i].image,NULL);
        vkFreeMemory(V.dev,transfer_cache[i].memory,NULL);
        transfer_cache_bytes-=transfer_cache[i].bytes;
        memset(&transfer_cache[i],0,sizeof transfer_cache[i]);
    }
}

static VkImage transfer_image(VkCommandBuffer cb, VkFormat fmt, uint32_t w, uint32_t h);
static VkImage transfer_image_planes(VkCommandBuffer cb,VkFormat fmt,uint32_t w,uint32_t h,
        VkImageAspectFlags planes) {
    dm_fg_pressure_report pressure=vk_fg_pressure_snapshot();
    uint64_t cap=pressure.fresh?pressure.down_cap:0;
    uint64_t fence=mtl_last_fence()+1;
    VkImage im=transfer_cache_acquire(fmt,w,h,fence,cap);
    int reused=im!=VK_NULL_HANDLE;
    if (!im) {
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, fmt, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
        VkResult r = vkCreateImage(V.dev, &ci, NULL, &im);
        if (r == VK_ERROR_DEVICE_LOST) VKCHK(r);
        if (r) { VKRED_ONCE(108, "transfer image creation failed (%d): %ux%u format %d, copy skipped", r, w, h, fmt); return VK_NULL_HANDLE; }
        VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, im, &rq);
        VkDeviceSize off; void *sub;
        VkDeviceMemory mem = vk_image_memory(&rq, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT), &off, &sub);
        if (!mem) { VKRED_ONCE(109, "transfer image allocation failed (%llu bytes): copy skipped", (unsigned long long)rq.size); vkDestroyImage(V.dev, im, NULL); return VK_NULL_HANDLE; }
        r = vkBindImageMemory(V.dev, im, mem, off);
        // Suballocated images stay on the normal retirement path. Only an
        // individually allocated, successfully bound image may be cached.
        if (sub) vk_defer_free_image_sub(im, sub);
        else if (r || !transfer_cache_keep(im,mem,fmt,w,h,rq.size,fence)) vk_defer_free_image(im, mem);
        if (r == VK_ERROR_DEVICE_LOST) VKCHK(r);
        if (r) { VKRED_ONCE(110, "transfer image memory binding failed (%d): copy skipped", r); return VK_NULL_HANDLE; }
    }
    // Every acquisition discards previous contents, even when a dropped
    // submission never executed its initial layout transition.
    VkAccessFlags access=VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    // Reusing a private image may follow earlier commands in this same
    // submission. Explicitly order their reads/writes before discarding
    // the old contents; UNDEFINED alone is not a memory dependency.
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, reused?access:0, access,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im, {planes, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, reused?VK_PIPELINE_STAGE_TRANSFER_BIT:VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    return im;
}
static VkImage transfer_image(VkCommandBuffer cb, VkFormat fmt, uint32_t w, uint32_t h) {
    return transfer_image_planes(cb,fmt,w,h,VK_IMAGE_ASPECT_COLOR_BIT);
}
#include "gfx_vk_resolution_transfer.h"
// Only the private single-mip, single-layer transfer image is consumed here.
// Outer guest barriers still protect aliasing and publication.
static void transfer_image_read_barrier(VkCommandBuffer cb, VkImage image) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &b);
}

static int resolution_display_copy_format(const p_copy_t2t *c) {
    if (!nx_rs_display_copy_shape(c)) return 0;
    const vkfmt_t *f=vk_fmt(c->src->d.format);
    if (!f || f->compressed || f->dec || f->is_int || f->depth || f->stencil) return 0;
    VkFormatProperties p = format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, f->vk);
    VkFormatFeatureFlags required=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if (c->flags&1) required|=VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    return (p.optimalTilingFeatures&required)==required;
}
// Direct physical-to-display reconstruction for certified whole-image
// copies. A native intermediate source is never allocated or restored.
// The normal presentation path still owns the destination and its fences.
static int resolution_copy_to_display(const p_copy_t2t *c) {
    if (!g_rs_replay || !vk_rs_cache_has_scaled() || !resolution_display_copy_format(c)) return 0;
    nx_rs_draw_extent src,dst;
    if (vk_rs_preflight_view(c->src,NULL,1,&src)!=1 ||
        vk_rs_preflight_view(c->dst,NULL,0,&dst)!=0) return 0;
    vkimg_t *s=vk_rs_copy_source(c->src);
    if (!s) return 0;
    vkimg_t *d=vk_tex(c->dst);
    if (!d) return 1; // same allocation failure as the native copy path
    if (s==d || !s->rs_backing || s->fmt!=d->fmt ||
        s->aspect!=VK_IMAGE_ASPECT_COLOR_BIT || d->aspect!=VK_IMAGE_ASPECT_COLOR_BIT ||
        d->w!=dst.lw || d->h!=dst.lh || d->samples!=1 || d->levels!=1 || d->layers!=1 ||
        (d->rs_backing && (d->rs_backing->physical_w!=d->w || d->rs_backing->physical_h!=d->h)) ||
        s->rs_backing->physical_w!=src.pw || s->rs_backing->physical_h!=src.ph ||
        !(s->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || !(d->usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return 0;
    VkCommandBuffer cb=vk_cmd();vk_tex_prepare(cb,s);vk_tex_prepare(cb,d);vk_img_barrier_all(cb);
    VkImageBlit b={.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},
        .srcOffsets={{0,0,0},{(int32_t)src.pw,(int32_t)src.ph,1}},
        .dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},
        .dstOffsets={{0,0,0},{(int32_t)dst.lw,(int32_t)dst.lh,1}}};
    vkCmdBlitImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,1,&b,
        (c->flags&1)?VK_FILTER_LINEAR:VK_FILTER_NEAREST);
    vk_tex_mark_written(d);vk_img_barrier_all(cb);
    // Scope admission proves this transfer ends the source's write phase.
    // Keep the guest blit for any later consumer of the display texture.
    if (g_rs_scope_end && (uint64_t)s->w*d->h==(uint64_t)d->w*s->h &&
        s->w<=d->w && s->h<=d->h && !d->novl)
        vk_present_offer_physical(s, d);
    return 1;
}
// Intra-transfer dependencies only order transfer accesses. The full
// guest command boundary barriers remain unchanged for other producers.
static void transfer_chain_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier b={VK_STRUCTURE_TYPE_MEMORY_BARRIER,NULL,
        VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&b,0,NULL,0,NULL);
}
// Reuse single-layer temporaries across an array conversion.
// Reserve both sides of a reversal before writing either destination.
static int array_transfer_staged(VkCommandBuffer cb,vkimg_t *s,vkimg_t *d,
        const vkfmt_t *sf,const vkfmt_t *df,VkImageSubresourceLayers ss,VkImageSubresourceLayers ds,
        const p_copy_t2t *c,int mir,int overlap,VkImage *release_src,VkImage *release_dst,VkImage *partner) {
    int resolve=!!(c->flags&DM_COPY_RESOLVE);
    VkImage si=s->img,di=d->img;
    uint32_t sw=c->sr.width,sh=c->sr.height,dw=c->dr.width,dh=c->dr.height;
    if (!resolve && (overlap || s->fmt!=sf->vk)) {
        si=transfer_image(cb,sf->vk,sw,sh);
        if (!si) return 0;
        *release_src=si;
    }
    if (resolve || d->fmt!=df->vk) {
        di=transfer_image(cb,resolve?s->fmt:df->vk,dw,dh);
        if (!di) {
            if (*release_src) {
                vk_img_barrier_all(cb);
                transfer_cache_release(*release_src,mtl_last_fence()+1);
                *release_src=VK_NULL_HANDLE;
            }
            return 0;
        }
        *release_dst=di;
    }
    VkImageSubresourceLayers tl={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    VkOffset3D so={c->sr.xoffset,c->sr.yoffset,0},doff={c->dr.xoffset,c->dr.yoffset,0};
    int reverse=overlap && (mir&CF_MIRROR_Z);
    if (reverse && dm_transfer_overlap(ss.baseArrayLayer,ss.layerCount-1,ds.baseArrayLayer,ds.layerCount-1)) {
        *partner=transfer_image(cb,sf->vk,sw,sh);
        if (!*partner) {
            vk_img_barrier_all(cb);
            uint64_t fence=mtl_last_fence()+1;
            transfer_cache_release(*release_src,fence);
            transfer_cache_release(*release_dst,fence);
            return 0;
        }
    }
    uint32_t done=0;
    for (uint32_t step=0;step<ss.layerCount;++step) {
        // Shifted ranges use memmove order. A reversal consists of isolated
        // layers and disjoint swaps on the intersection of the ranges.
        uint32_t i=overlap && !reverse && ds.baseArrayLayer>ss.baseArrayLayer ?
            ss.layerCount-1-step:step;
        uint32_t other=ds.baseArrayLayer+(ss.layerCount-1-i)-ss.baseArrayLayer;
        int pair=reverse && other<ss.layerCount && other!=i;
        if (pair && other<i) continue;
        if (pair) {
            VkImageSubresourceLayers saved=ss;
            saved.baseArrayLayer+=other;
            saved.layerCount=1;
            VkImageCopy cp={saved,so,tl,{0,0,0},{sw,sh,1}};
            vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,*partner,VK_IMAGE_LAYOUT_GENERAL,1,&cp);
            transfer_image_read_barrier(cb,*partner);
        }
        for (int side=0;side<=pair;++side) {
            if (side) i=other;
            VkImageSubresourceLayers sl=ss,dl=ds;
            sl.baseArrayLayer+=i;
            dl.baseArrayLayer+=(mir&CF_MIRROR_Z)?ss.layerCount-1-i:i;
            sl.layerCount=dl.layerCount=1;
            if (resolve) {
                VkImageResolve r={sl,so,tl,{0,0,0},{sw,sh,1}};
                vkCmdResolveImage(cb,si,VK_IMAGE_LAYOUT_GENERAL,di,VK_IMAGE_LAYOUT_GENERAL,1,&r);
            } else {
                VkImageBlit r={sl,{so,{so.x+(int32_t)sw,so.y+(int32_t)sh,1}},
                               dl,{doff,{doff.x+(int32_t)dw,doff.y+(int32_t)dh,1}}};
                if (si!=s->img) {
                    if (!side) {
                        VkImageCopy cp={sl,so,tl,{0,0,0},{sw,sh,1}};
                        vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,si,VK_IMAGE_LAYOUT_GENERAL,1,&cp);
                        transfer_image_read_barrier(cb,si);
                    }
                    r.srcSubresource=tl;r.srcOffsets[0]=(VkOffset3D){0,0,0};r.srcOffsets[1]=(VkOffset3D){sw,sh,1};
                }
                if (di!=d->img) {
                    r.dstSubresource=tl;r.dstOffsets[0]=(VkOffset3D){0,0,0};r.dstOffsets[1]=(VkOffset3D){dw,dh,1};
                }
                if (mir&CF_MIRROR_X) {int32_t x=r.dstOffsets[0].x;r.dstOffsets[0].x=r.dstOffsets[1].x;r.dstOffsets[1].x=x;}
                if (mir&CF_MIRROR_Y) {int32_t y=r.dstOffsets[0].y;r.dstOffsets[0].y=r.dstOffsets[1].y;r.dstOffsets[1].y=y;}
                vkCmdBlitImage(cb,side?*partner:si,VK_IMAGE_LAYOUT_GENERAL,di,VK_IMAGE_LAYOUT_GENERAL,1,&r,(c->flags&1)?VK_FILTER_LINEAR:VK_FILTER_NEAREST);
            }
            if (di!=d->img) {
                transfer_image_read_barrier(cb,di);
                VkImageCopy back={tl,{0,0,0},dl,doff,{dw,dh,1}};
                vkCmdCopyImage(cb,di,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,1,&back);
            }
            // The next layer overwrites private staging storage. Order prior
            // reads and writes, including the copy back, before reusing it.
            if (++done<ss.layerCount && (si!=s->img || di!=d->img)) transfer_chain_barrier(cb);
        }
    }
    return 1;
}

static void copy_t2t(const p_copy_t2t *c) {
    vk_end_pass();
    if (resolution_copy_to_display(c)) return;
    vkimg_t *s = vk_tex(c->src), *d = vk_tex(c->dst);
    if (!s || !d) return;
    const vkfmt_t *sf = vk_fmt(c->src->d.format), *df = vk_fmt(c->dst->d.format);
    if (!sf || !df) return;
    vk_watch(s, "copy source"); vk_watch(d, "copy destination");
    VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, s); vk_tex_prepare(cb, d); vk_img_barrier_all(cb);
    // Early validation/no-op exits below record no work after this barrier;
    // do not repeat it. Keep synchronization around actual transfers.
    VkImageSubresourceLayers ss = sub_of(s, &c->sv, c->has_sv, c->sr.zoffset), ds = sub_of(d, &c->dv, c->has_dv, c->dr.zoffset);
    if (ss.mipLevel >= s->levels || ds.mipLevel >= d->levels || ss.mipLevel >= 32 || ds.mipLevel >= 32 ||
        ss.baseArrayLayer >= s->layers || ds.baseArrayLayer >= d->layers ||
        transfer_aspects(s) != transfer_aspects(d)) {
        VKRED_ONCE(72, "texture copy subresource or logical aspect mismatch: skipped");
        return;
    }
    // Vulkan refuses (vkEndCommandBuffer fails for the whole submission) a region outside either image or a blit the format cannot do: regions are clipped
    // to both images' levels, a copy with nothing left is skipped
    int32_t sw = (int32_t)(s->w >> ss.mipLevel ? s->w >> ss.mipLevel : 1), sh = (int32_t)(s->h >> ss.mipLevel ? s->h >> ss.mipLevel : 1);
    int32_t dw = (int32_t)(d->w >> ds.mipLevel ? d->w >> ds.mipLevel : 1), dh = (int32_t)(d->h >> ds.mipLevel ? d->h >> ds.mipLevel : 1);
    p_copy_t2t k = *c; c = &k;
    // NVNcopyFlags: LINEAR_FILTER 1, ENGINE_2D 2 (nothing to do here), MIRROR_X 4, MIRROR_Y 8, MIRROR_Z 0x10: a mirrored copy is a blit with the destination's offsets
    // swapped. Pokémon Sword 1.3.2 captures its picture for a door's fade with MIRROR_Y (its lower-left origin image turned over) and draws it back; copied
    // unmirrored, the fade showed the room upside down for 7 frames (Odin 2, 2026-11-13)
    int mir = (int)(k.flags & (CF_MIRROR_X | CF_MIRROR_Y | CF_MIRROR_Z));
    if (k.flags & ~(DM_COPY_RESOLVE | 1u | 2u | CF_MIRROR_X | CF_MIRROR_Y | CF_MIRROR_Z)) VKRED_ONCE(77, "texture copy flags %#x: unknown bit not done", k.flags & ~DM_COPY_RESOLVE);
    if (k.sr.height<0 || k.dr.height<0) {
        VKRED_ONCE(72,"negative texture copy height: skipped"); return;
    }
    if (!k.sr.height) k.sr.height=1;
    if (!k.dr.height) k.dr.height=1;
    if (ss.mipLevel >= s->levels || ds.mipLevel >= d->levels || k.sr.xoffset < 0 || k.sr.yoffset < 0 || k.dr.xoffset < 0 || k.dr.yoffset < 0 || k.sr.xoffset >= sw || k.sr.yoffset >= sh || k.dr.xoffset >= dw || k.dr.yoffset >= dh) {
        VKRED_ONCE(72, "texture copy outside its images (src %dx%d @%d,%d of %dx%d level %u, dst %dx%d @%d,%d of %dx%d level %u): skipped", c->sr.width, c->sr.height, c->sr.xoffset, c->sr.yoffset, sw, sh, ss.mipLevel,
                   c->dr.width, c->dr.height, c->dr.xoffset, c->dr.yoffset, dw, dh, ds.mipLevel); return; }
    int same = k.sr.width == k.dr.width && k.sr.height == k.dr.height;
    if (k.sr.width > sw - k.sr.xoffset) { VKRED_ONCE(73, "texture copy source region clipped to its image"); k.sr.width = sw - k.sr.xoffset; if (same) k.dr.width = k.sr.width; }
    if (k.sr.height > sh - k.sr.yoffset) { VKRED_ONCE(73, "texture copy source region clipped to its image"); k.sr.height = sh - k.sr.yoffset; if (same) k.dr.height = k.sr.height; }
    if (k.dr.width > dw - k.dr.xoffset) { VKRED_ONCE(74, "texture copy destination region clipped to its image"); k.dr.width = dw - k.dr.xoffset; if (same) k.sr.width = k.dr.width; }
    if (k.dr.height > dh - k.dr.yoffset) { VKRED_ONCE(74, "texture copy destination region clipped to its image"); k.dr.height = dh - k.dr.yoffset; if (same) k.sr.height = k.dr.height; }
    if (k.sr.width <= 0 || k.sr.height <= 0 || k.dr.width <= 0 || k.dr.height <= 0) { return; }
    int32_t sz,dz;
    uint32_t sd,dd;
    uint32_t smd=s->d>>ss.mipLevel, dmd=d->d>>ds.mipLevel;
    if (!dm_transfer_z(s->layers,smd?smd:1,ss.baseArrayLayer,k.sr.zoffset,k.sr.depth,&ss.layerCount,&sz,&sd) ||
        !dm_transfer_z(d->layers,dmd?dmd:1,ds.baseArrayLayer,k.dr.zoffset,k.dr.depth,&ds.layerCount,&dz,&dd) ||
        ss.layerCount!=ds.layerCount || sd!=dd) {
        VKRED_ONCE(72, "texture copy layer or volume range mismatch: skipped"); return;
    }
    // Reverse the destination layer order separately from XY filtering.
    // Raw copies keep their batched path, blits use single-layer regions.
    int reverse_layers=0;
    if (mir&CF_MIRROR_Z) {
        if (ss.layerCount>1) {
            if ((k.flags&DM_COPY_RESOLVE) || transfer_aspects(s)!=VK_IMAGE_ASPECT_COLOR_BIT) {
                VKRED_ONCE(77,"array-layer mirror Z requires unsupported conversion: skipped"); return;
            }
            reverse_layers=1;
            mir&=~CF_MIRROR_Z;
        } else if (sd==1) mir&=~CF_MIRROR_Z;
    }
    int blit=mir || !(k.sr.width == k.dr.width && k.sr.height == k.dr.height && sf->vk == df->vk);
    // Validate each native compressed region against its own mip edge.
    // Decoded BC images have uncompressed physical texels.
    if (!blit && !(k.flags&DM_COPY_RESOLVE) &&
        ((sf->compressed && !sf->dec &&
          (!dm_transfer_block_axis(sw,k.sr.xoffset,k.sr.width,sf->bw) ||
           !dm_transfer_block_axis(sh,k.sr.yoffset,k.sr.height,sf->bh))) ||
         (df->compressed && !df->dec &&
          (!dm_transfer_block_axis(dw,k.dr.xoffset,k.dr.width,df->bw) ||
           !dm_transfer_block_axis(dh,k.dr.yoffset,k.dr.height,df->bh))))) {
        VKRED_ONCE(75,"native compressed texture copy has invalid block geometry: skipped"); return;
    }
    // Temporary conversion images are single-layer 2D. Native copies
    // can carry every selected layer/slice; do not truncate staging.
    int multi=ss.layerCount>1 || sd>1 || sz || dz ||
        s->vtype==VK_IMAGE_VIEW_TYPE_3D || d->vtype==VK_IMAGE_VIEW_TYPE_3D;
    int resolve_twin=sf->vk==s->fmt && sf->vk==df->vk &&
        ((s->fmt==VK_FORMAT_R8G8B8A8_SRGB && d->fmt==VK_FORMAT_R8G8B8A8_UNORM) ||
         (s->fmt==VK_FORMAT_B8G8R8A8_SRGB && d->fmt==VK_FORMAT_B8G8R8A8_UNORM));
    int array_eligible=ss.layerCount>1 && sd==1 && !sz && !dz && s->d==1 && d->d==1 &&
        s->vtype!=VK_IMAGE_VIEW_TYPE_1D && s->vtype!=VK_IMAGE_VIEW_TYPE_1D_ARRAY && s->vtype!=VK_IMAGE_VIEW_TYPE_3D &&
        d->vtype!=VK_IMAGE_VIEW_TYPE_1D && d->vtype!=VK_IMAGE_VIEW_TYPE_1D_ARRAY && d->vtype!=VK_IMAGE_VIEW_TYPE_3D &&
        transfer_aspects(s)==VK_IMAGE_ASPECT_COLOR_BIT && !sf->compressed && !df->compressed;
    int array_staged=array_eligible &&
        ((k.flags&DM_COPY_RESOLVE)?resolve_twin:(blit && (reverse_layers || s->fmt!=sf->vk || d->fmt!=df->vk)));
    if (reverse_layers && blit && !array_staged) {
        VKRED_ONCE(77,"unsupported reversed array blit geometry"); return;
    }
    if (!array_staged && multi && ((k.flags&DM_COPY_RESOLVE) || blit) &&
        (s->fmt!=sf->vk || d->fmt!=df->vk || (k.flags&DM_COPY_RESOLVE && (sd!=1 || sz || dz ||
        s->vtype==VK_IMAGE_VIEW_TYPE_3D || d->vtype==VK_IMAGE_VIEW_TYPE_3D || s->fmt!=d->fmt)))) {
        VKRED_ONCE(75, "multi-slice transfer requires unsupported staging: skipped"); return;
    }
    // Resolve admission applies to equal-format images too. Raw copies
    // require equal sample counts; blits must be single-sampled.
    if (k.flags & DM_COPY_RESOLVE) {
        if (transfer_aspects(s) != VK_IMAGE_ASPECT_COLOR_BIT || s->samples <= 1 || d->samples != 1 ||
            ss.mipLevel || mir || k.sr.width != k.dr.width || k.sr.height != k.dr.height) {
            VKRED_ONCE(107, "invalid resolve geometry, aspects or samples: skipped"); return;
        }
    } else if (s->samples != d->samples || (blit && s->samples != 1) ||
               (transfer_aspects(s) != VK_IMAGE_ASPECT_COLOR_BIT && s->fmt != d->fmt)) {
        VKRED_ONCE(75, "texture transfer incompatible samples or depth/stencil formats: skipped"); return;
    }
    if (!(c->flags & DM_COPY_RESOLVE) && blit) {   // a blit: both formats must allow it (and linear filtering)
        if (transfer_aspects(s)==VK_IMAGE_ASPECT_COLOR_BIT &&
            !dm_transfer_blit_numeric(sf->is_int,sf->is_sint,df->is_int,df->is_sint)) {
            VKRED_ONCE(75,"texture blit numeric classes incompatible: skipped"); return;
        }
        VkFormatProperties sp = format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, sf->vk);
        VkFormatProperties dp = format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, df->vk);
        if (!(sp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !(dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) || (s->aspect != d->aspect)) {
            if (depth_scale(cb, s, d, ss, ds, &k)) return;
            VKRED_ONCE(75, "texture blit between formats %d → %d that cannot be blitted (%dx%d → %dx%d, present %llu): skipped", s->fmt, d->fmt, k.sr.width, k.sr.height, k.dr.width, k.dr.height, (unsigned long long)g_tex_frame); vk_img_barrier_all(cb); return; }
        if (sf->is_int || !(sp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) || (s->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) k.flags &= ~1u;   // nearest where linear is not allowed
    }
    if (!mir && !reverse_layers && s == d && sf->vk == df->vk && !memcmp(&ss, &ds, sizeof ss) && k.sr.xoffset == k.dr.xoffset && k.sr.yoffset == k.dr.yoffset && k.sr.width == k.dr.width && k.sr.height == k.dr.height && k.sr.zoffset == k.dr.zoffset) {
        return; }   // a copy of a region onto itself (two textures over the same storage): nothing to do, and Vulkan forbids overlapping copies
    // Vulkan disallows overlapping source/destination memory. For a blit,
    // conservatively protect the whole overlapping subresource when using
    // linear filtering, which can sample beyond the nominal source box.
    int overlap=s->img==d->img && ss.mipLevel==ds.mipLevel &&
        dm_transfer_overlap(ss.baseArrayLayer,ss.layerCount,ds.baseArrayLayer,ds.layerCount) &&
        ((blit && (k.flags&1)) ||
        (dm_transfer_overlap((uint32_t)sz,sd,(uint32_t)dz,dd) &&
         dm_transfer_overlap((uint32_t)k.sr.xoffset,(uint32_t)k.sr.width,(uint32_t)k.dr.xoffset,(uint32_t)k.dr.width) &&
         dm_transfer_overlap((uint32_t)k.sr.yoffset,(uint32_t)k.sr.height,(uint32_t)k.dr.yoffset,(uint32_t)k.dr.height)));
    // Equal-format array copies use ordered chunks or one private slice.
    // Both compressed regions have already passed native block validation.
    int array_overlap=overlap && !blit && !(k.flags&DM_COPY_RESOLVE) &&
        ss.layerCount>1 && s->vtype==VK_IMAGE_VIEW_TYPE_2D_ARRAY && d->vtype==VK_IMAGE_VIEW_TYPE_2D_ARRAY &&
        s->d==1 && d->d==1 && !sz && !dz && sd==1 && dd==1 &&
        s->samples==1 && d->samples==1 && s->fmt==d->fmt &&
        transfer_aspects(s)==VK_IMAGE_ASPECT_COLOR_BIT;
    // Shifted Z ranges admit disjoint, ordered 3D copies, including
    // block-aligned BC regions. No 2D temporary or slice view is needed.
    int volume_overlap=overlap && !blit && !(k.flags&DM_COPY_RESOLVE) &&
        s->vtype==VK_IMAGE_VIEW_TYPE_3D && d->vtype==VK_IMAGE_VIEW_TYPE_3D &&
        s->fmt==d->fmt && transfer_aspects(s)==VK_IMAGE_ASPECT_COLOR_BIT;
    int stage_overlap=overlap && (!blit || (s->fmt==sf->vk && d->fmt==df->vk));
    if (array_eligible && overlap && blit && !(k.flags&DM_COPY_RESOLVE)) array_staged=1;
    int depth_overlap=overlap && !multi && s->samples==1 && !(k.flags&DM_COPY_RESOLVE) &&
        transfer_aspects(s)!=VK_IMAGE_ASPECT_COLOR_BIT && s->fmt==sf->vk && d->fmt==df->vk &&
        s->vtype!=VK_IMAGE_VIEW_TYPE_1D && s->vtype!=VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    if (!array_staged && !depth_overlap && stage_overlap && !array_overlap && !volume_overlap && (multi || s->samples!=1 || transfer_aspects(s)!=VK_IMAGE_ASPECT_COLOR_BIT)) {
        VKRED_ONCE(75,"overlapping texture transfer requires unsupported staging: skipped"); return;
    }
    // Consume the current aliased contents before a raw copy, and preserve
    // unwritten destination texels for a partial transfer.
    if (!vk_tex_plain_alias_sync(cb, s)) return;
    int alias_dst = plain_alias_region_kind(d, ds, (VkOffset3D){c->dr.xoffset,c->dr.yoffset,c->dr.zoffset},
        (VkExtent3D){(uint32_t)c->dr.width,(uint32_t)c->dr.height,(uint32_t)(c->dr.depth ? c->dr.depth : 1)});
    int alias_src = plain_alias_region_kind(s, ss, (VkOffset3D){c->sr.xoffset,c->sr.yoffset,c->sr.zoffset},
        (VkExtent3D){(uint32_t)c->sr.width,(uint32_t)c->sr.height,(uint32_t)(c->sr.depth ? c->sr.depth : 1)});
    if (alias_dst == 1 && !vk_tex_plain_alias_sync(cb, d)) return;
    int alias_complete = alias_src && alias_dst && s != d &&
        !(c->flags & DM_COPY_RESOLVE) && !mir && sf->vk == df->vk && s->fmt == sf->vk && d->fmt == df->vk &&
        c->sr.width == c->dr.width && c->sr.height == c->dr.height &&
        (s->pool != d->pool || (s->off >= d->off ? (uint64_t)(s->off-d->off) >= (uint64_t)d->size :
                                                   (uint64_t)(d->off-s->off) >= (uint64_t)s->size)) &&
        vk_tex_plain_alias_compute_base(s) && (alias_dst == 2 || vk_tex_plain_alias_compute_base(d));
    VkImage release_src=VK_NULL_HANDLE, release_dst=VK_NULL_HANDLE,partner=VK_NULL_HANDLE;
    if (depth_overlap) {
        // Transition the physical planes together. Copy only guest-visible
        // planes, including when STENCIL8 is backed by a combined image.
        VkExtent3D extent={(uint32_t)c->sr.width,(uint32_t)c->sr.height,1};
        VkImage tmp=transfer_image_planes(cb,s->fmt,extent.width,extent.height,s->aspect);
        if (!tmp) return;
        release_src=tmp;
        VkImageSubresourceLayers tl={ss.aspectMask,0,0,1};
        VkImageCopy first[2]={{ss,{c->sr.xoffset,c->sr.yoffset,0},tl,{0,0,0},extent}};
        VkImageCopy back[2]={{tl,{0,0,0},ds,{c->dr.xoffset,c->dr.yoffset,0},extent}};
        uint32_t count=copy_both_depth_stencil(s,d)?2:1;
        if (count==2) {
            first[1]=first[0];back[1]=back[0];
            first[1].srcSubresource.aspectMask=first[1].dstSubresource.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;
            back[1].srcSubresource.aspectMask=back[1].dstSubresource.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;
        }
        vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,tmp,VK_IMAGE_LAYOUT_GENERAL,count,first);
        VkImageMemoryBarrier ready={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,NULL,
            VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_GENERAL,
            VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,tmp,{s->aspect,0,1,0,1}};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,1,&ready);
        if (!blit) vkCmdCopyImage(cb,tmp,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,count,back);
        else for (uint32_t plane=0;plane<count;plane++) {
            VkOffset3D lo=back[plane].dstOffset,hi={lo.x+c->dr.width,lo.y+c->dr.height,1};
            if (mir&CF_MIRROR_X) {int32_t x=lo.x;lo.x=hi.x;hi.x=x;}
            if (mir&CF_MIRROR_Y) {int32_t y=lo.y;lo.y=hi.y;hi.y=y;}
            VkImageBlit region={back[plane].srcSubresource,{{0,0,0},{c->sr.width,c->sr.height,1}},
                                back[plane].dstSubresource,{lo,hi}};
            vkCmdBlitImage(cb,tmp,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,1,&region,VK_FILTER_NEAREST);
        }
    } else if (array_staged) {
        if (!array_transfer_staged(cb,s,d,sf,df,ss,ds,c,mir|(reverse_layers?CF_MIRROR_Z:0),overlap,&release_src,&release_dst,&partner)) return;
    } else if (c->flags & DM_COPY_RESOLVE) {
        VkImageResolve r = {ss, {c->sr.xoffset, c->sr.yoffset, 0}, ds, {c->dr.xoffset, c->dr.yoffset, 0}, {(uint32_t)c->sr.width, (uint32_t)c->sr.height, 1}};
        if (s->fmt == d->fmt) vkCmdResolveImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        else {   // MSAA sRGB is not a family image; its single-sample target can be UNORM.
            if (s->aspect != VK_IMAGE_ASPECT_COLOR_BIT || d->aspect != VK_IMAGE_ASPECT_COLOR_BIT || s->samples <= 1 || d->samples != 1 ||
                sf->vk != s->fmt || sf->vk != df->vk ||
                !((s->fmt == VK_FORMAT_R8G8B8A8_SRGB && d->fmt == VK_FORMAT_R8G8B8A8_UNORM) ||
                  (s->fmt == VK_FORMAT_B8G8R8A8_SRGB && d->fmt == VK_FORMAT_B8G8R8A8_UNORM))) {
                VKRED_ONCE(107, "texture resolve between incompatible image formats %d -> %d (texture formats %d -> %d): skipped", s->fmt, d->fmt, sf->vk, df->vk);
                vk_img_barrier_all(cb); return;
            }
            VkImage tmp = transfer_image(cb, s->fmt, r.extent.width, r.extent.height); if (!tmp) return;
            release_src=tmp;
            VkImageCopy cp = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, ds, r.dstOffset, r.extent};
            r.dstSubresource = cp.srcSubresource; r.dstOffset = cp.srcOffset;
            vkCmdResolveImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, tmp, VK_IMAGE_LAYOUT_GENERAL, 1, &r); transfer_image_read_barrier(cb, tmp);
            vkCmdCopyImage(cb, tmp, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
        }
    } else if (!mir && c->sr.width == c->dr.width && c->sr.height == c->dr.height && sf->vk == df->vk) {
        VkImageCopy r = {ss, {c->sr.xoffset, c->sr.yoffset, sz}, ds, {c->dr.xoffset, c->dr.yoffset, dz},
                         {(uint32_t)c->sr.width, (uint32_t)c->sr.height, sd}};
        if (array_overlap || volume_overlap) {
            int volume_shift=volume_overlap && sz!=dz;
            if (!reverse_layers && (volume_shift || ss.baseArrayLayer!=ds.baseArrayLayer)) {
                // Every command has disjoint source/destination layers.
                // Order chunks before touching a layer read by an earlier one.
                uint32_t src=volume_shift?(uint32_t)sz:ss.baseArrayLayer;
                uint32_t dst=volume_shift?(uint32_t)dz:ds.baseArrayLayer;
                uint32_t count=volume_shift?sd:ss.layerCount;
                uint32_t left=count;
                while (left) {
                    uint32_t start,n=dm_transfer_layer_chunk(src,dst,left,&start);
                    if (dst<src) start+=count-left;
                    VkImageCopy part=r;
                    if (volume_shift) {
                        part.srcOffset.z+=start;
                        part.dstOffset.z+=start;
                        part.extent.depth=n;
                    } else {
                        part.srcSubresource.baseArrayLayer+=start;
                        part.dstSubresource.baseArrayLayer+=start;
                        part.srcSubresource.layerCount=part.dstSubresource.layerCount=n;
                    }
                    vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,1,&part);
                    left-=n;
                    if (left) transfer_chain_barrier(cb);
                }
            } else {
                // A reversed mapping is its own inverse on the intersection.
                // Save A, move B to A, then restore A into B. Outside the
                // intersection destinations cannot clobber another source.
                // Maintenance1 also permits one 3D slice per 2D staging copy.
                VkImage tmp=transfer_image(cb,s->fmt,r.extent.width,r.extent.height);
                if (!tmp) return;
                release_src=tmp;
                VkImageSubresourceLayers tl={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
                uint32_t count=volume_overlap?sd:ss.layerCount;
                int used=0;
                for (uint32_t i=0;i<count;++i) {
                    VkImageCopy part=r;
                    part.srcSubresource.layerCount=part.dstSubresource.layerCount=1;
                    part.extent.depth=1;
                    if (volume_overlap) {
                        part.srcOffset.z+=i;
                        part.dstOffset.z+=i;
                    } else {
                        part.srcSubresource.baseArrayLayer+=i;
                        part.dstSubresource.baseArrayLayer+=reverse_layers?count-1-i:i;
                    }
                    uint32_t a=part.srcSubresource.baseArrayLayer,b=part.dstSubresource.baseArrayLayer;
                    if (reverse_layers && (b<ss.baseArrayLayer || b-ss.baseArrayLayer>=count)) {
                        vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,1,&part);
                        continue;
                    }
                    if (a>b) continue; // pair already emitted
                    if (used) transfer_chain_barrier(cb);
                    used=1;
                    VkImageCopy first=part,back=part;
                    first.dstSubresource=tl;first.dstOffset=(VkOffset3D){0,0,0};
                    back.srcSubresource=tl;back.srcOffset=(VkOffset3D){0,0,0};
                    vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,tmp,VK_IMAGE_LAYOUT_GENERAL,1,&first);
                    transfer_image_read_barrier(cb,tmp);
                    if (a!=b) {
                        VkImageCopy other=part;
                        other.srcSubresource.baseArrayLayer=b;
                        other.dstSubresource.baseArrayLayer=a;
                        vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,1,&other);
                        transfer_chain_barrier(cb);
                    }
                    vkCmdCopyImage(cb,tmp,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,1,&back);
                }
            }
        } else if (reverse_layers) {
            // Overlapping reversed transfers were rejected above.
            // All individual source/destination regions are independent.
            VkImageCopy regions[16];
            for (uint32_t i=0;i<ss.layerCount;) {
                uint32_t n=ss.layerCount-i;
                if (n>16) n=16;
                for (uint32_t j=0;j<n;++j) {
                    regions[j]=r;
                    regions[j].srcSubresource.baseArrayLayer=ss.baseArrayLayer+i+j;
                    regions[j].dstSubresource.baseArrayLayer=dm_transfer_reverse_layer(ds.baseArrayLayer,ds.layerCount,i+j);
                    regions[j].srcSubresource.layerCount=regions[j].dstSubresource.layerCount=1;
                }
                vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,n,regions);
                i+=n;
            }
        } else if (stage_overlap) {
            VkImage tmp=transfer_image(cb,s->fmt,r.extent.width,r.extent.height);
            if (!tmp) return;
            release_src=tmp;
            VkImageSubresourceLayers tl={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            VkImageCopy first={ss,r.srcOffset,tl,{0,0,0},r.extent};
            vkCmdCopyImage(cb,s->img,VK_IMAGE_LAYOUT_GENERAL,tmp,VK_IMAGE_LAYOUT_GENERAL,1,&first);
            transfer_image_read_barrier(cb,tmp);
            r.srcSubresource=tl;r.srcOffset=(VkOffset3D){0,0,0};
            vkCmdCopyImage(cb,tmp,VK_IMAGE_LAYOUT_GENERAL,d->img,VK_IMAGE_LAYOUT_GENERAL,1,&r);
        } else if (copy_both_depth_stencil(s,d)) {
            VkImageCopy copy[2] = {r, r};
            copy[1].srcSubresource.aspectMask = copy[1].dstSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
            vkCmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 2, copy);
        } else vkCmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else if (!multi && !overlap && direct_format_blit(cb,s,d,sf,df,c)) {
        // Same destination publication and guest barriers as the transfer path.
    } else {
        VkImageBlit r = {ss, {{c->sr.xoffset, c->sr.yoffset, sz}, {c->sr.xoffset + c->sr.width, c->sr.yoffset + c->sr.height, sz+(int32_t)sd}},
                         ds, {{c->dr.xoffset, c->dr.yoffset, dz}, {c->dr.xoffset + c->dr.width, c->dr.yoffset + c->dr.height, dz+(int32_t)dd}}};
        VkImage si = s->img, di = d->img;
        VkImageCopy back = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, ds, r.dstOffsets[0], {(uint32_t)c->dr.width, (uint32_t)c->dr.height, 1}};
        if (s->fmt != sf->vk || stage_overlap) {
            si = transfer_image(cb, sf->vk, (uint32_t)c->sr.width, (uint32_t)c->sr.height); if (!si) return;
            release_src=si;
            VkImageCopy cp = {ss, r.srcOffsets[0], {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)c->sr.width, (uint32_t)c->sr.height, 1}};
            vkCmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, si, VK_IMAGE_LAYOUT_GENERAL, 1, &cp); transfer_image_read_barrier(cb, si);
            r.srcSubresource = cp.dstSubresource; r.srcOffsets[0] = cp.dstOffset; r.srcOffsets[1] = (VkOffset3D){c->sr.width, c->sr.height, 1};
        }
        if (d->fmt != df->vk) {
            di = transfer_image(cb, df->vk, (uint32_t)c->dr.width, (uint32_t)c->dr.height);
            if (!di) {
                // The source staging copy was already recorded. Order it
                // before releasing its same-submission cache reservation.
                if (release_src) {
                    vk_img_barrier_all(cb);
                    transfer_cache_release(release_src,mtl_last_fence()+1);
                }
                return;
            }
            release_dst=di;
            r.dstSubresource = back.srcSubresource; r.dstOffsets[0] = back.srcOffset; r.dstOffsets[1] = (VkOffset3D){c->dr.width, c->dr.height, 1};
        }
        if (mir & CF_MIRROR_X) { int32_t x = r.dstOffsets[0].x; r.dstOffsets[0].x = r.dstOffsets[1].x; r.dstOffsets[1].x = x; }
        if (mir & CF_MIRROR_Y) { int32_t y = r.dstOffsets[0].y; r.dstOffsets[0].y = r.dstOffsets[1].y; r.dstOffsets[1].y = y; }
        if (mir & CF_MIRROR_Z) { int32_t z = r.dstOffsets[0].z; r.dstOffsets[0].z = r.dstOffsets[1].z; r.dstOffsets[1].z = z; }
        vkCmdBlitImage(cb, si, VK_IMAGE_LAYOUT_GENERAL, di, VK_IMAGE_LAYOUT_GENERAL, 1, &r, (c->flags & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        if (copy_both_depth_stencil(s,d) && si == s->img && di == d->img) {
            r.srcSubresource.aspectMask = r.dstSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
            vkCmdBlitImage(cb, si, VK_IMAGE_LAYOUT_GENERAL, di, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST);
        }
        if (di != d->img) { transfer_image_read_barrier(cb, di); vkCmdCopyImage(cb, di, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &back); }
    }
    const int observe = g_pd_state == 1 && g_pd_full;
    // Exact full-image color transfers may contribute a dependency edge.
    // Partial, aliased, mirrored, multisampled and converted copies still
    // publish writes, but cannot propagate a known full color input.
    const char *status = c->flags & DM_COPY_RESOLVE ? "recorded-resolve" : "recorded";
    if (observe && !(c->flags & DM_COPY_RESOLVE) && !mir && s != d &&
        s->fmt == d->fmt && s->fmt == sf->vk && d->fmt == df->vk &&
        s->samples == 1 && d->samples == 1 && s->d == 1 && d->d == 1 &&
        ss.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && ds.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
        ss.layerCount == 1 && ds.layerCount == 1 &&
        !c->sr.xoffset && !c->sr.yoffset && !c->dr.xoffset && !c->dr.yoffset &&
        c->sr.width == sw && c->sr.height == sh && c->dr.width == dw && c->dr.height == dh)
        status = "recorded-full-color-transfer";
    if (observe) surface_transfer(s, ss, "copy-source", status);
    vk_tex_mark_written(d);
    plain_alias_certify_transfer(d, alias_complete);
    if (observe) surface_transfer(d, ds, "copy-destination", status);
    vk_img_barrier_all(cb);
    // The same-queue full barrier orders all preceding temporary reads
    // and writes before the next copy's discard/layout transition.
    if (release_src || release_dst) {
        uint64_t fence=mtl_last_fence()+1;
        transfer_cache_release(release_src,fence);
        transfer_cache_release(release_dst,fence);
        if (partner) transfer_cache_release(partner,fence);
    }
}
// Admit only exact native R/RG formats, not packed, decoded, expanded,
// or swizzled reinterpretations. Keep all other format policies unchanged.
static unsigned clear_native_channels(int logical,VkFormat physical) {
    switch (logical) {
    case NVN_FORMAT_R8: return physical==VK_FORMAT_R8_UNORM?1:15;
    case NVN_FORMAT_R8SN: return physical==VK_FORMAT_R8_SNORM?1:15;
    case NVN_FORMAT_R8UI: return physical==VK_FORMAT_R8_UINT?1:15;
    case NVN_FORMAT_R8I: return physical==VK_FORMAT_R8_SINT?1:15;
    case NVN_FORMAT_R16F: return physical==VK_FORMAT_R16_SFLOAT?1:15;
    case NVN_FORMAT_R16: return physical==VK_FORMAT_R16_UNORM?1:15;
    case NVN_FORMAT_R16SN: return physical==VK_FORMAT_R16_SNORM?1:15;
    case NVN_FORMAT_R16UI: return physical==VK_FORMAT_R16_UINT?1:15;
    case NVN_FORMAT_R16I: return physical==VK_FORMAT_R16_SINT?1:15;
    case NVN_FORMAT_R32F: return physical==VK_FORMAT_R32_SFLOAT?1:15;
    case NVN_FORMAT_R32UI: return physical==VK_FORMAT_R32_UINT?1:15;
    case NVN_FORMAT_R32I: return physical==VK_FORMAT_R32_SINT?1:15;
    case NVN_FORMAT_RG8: return physical==VK_FORMAT_R8G8_UNORM?3:15;
    case NVN_FORMAT_RG8SN: return physical==VK_FORMAT_R8G8_SNORM?3:15;
    case NVN_FORMAT_RG8UI: return physical==VK_FORMAT_R8G8_UINT?3:15;
    case NVN_FORMAT_RG8I: return physical==VK_FORMAT_R8G8_SINT?3:15;
    case NVN_FORMAT_RG16F: return physical==VK_FORMAT_R16G16_SFLOAT?3:15;
    case NVN_FORMAT_RG16: return physical==VK_FORMAT_R16G16_UNORM?3:15;
    case NVN_FORMAT_RG16SN: return physical==VK_FORMAT_R16G16_SNORM?3:15;
    case NVN_FORMAT_RG16UI: return physical==VK_FORMAT_R16G16_UINT?3:15;
    case NVN_FORMAT_RG16I: return physical==VK_FORMAT_R16G16_SINT?3:15;
    case NVN_FORMAT_RG32F: return physical==VK_FORMAT_R32G32_SFLOAT?3:15;
    case NVN_FORMAT_RG32UI: return physical==VK_FORMAT_R32G32_UINT?3:15;
    case NVN_FORMAT_RG32I: return physical==VK_FORMAT_R32G32_SINT?3:15;
    default:return 15;
    }
}
static void clear_tex(const p_clear_tex *c) {
    if (!(c->mask&15u)) return;
    vk_end_pass();
    vkimg_t *im = NULL;
    if (g_rs_replay && vk_rs_cache_has_scaled()) im=vk_rs_native_for_full_clear(c);
    if (!im) im=vk_tex(c->tex);
    if (!im) return;
    VkImageSubresourceLayers l = sub_of(im, &c->view, c->has_view, c->r.zoffset);
    uint32_t nz=c->r.depth>0?(uint32_t)c->r.depth:1;
    VkImageSubresourceRange rg = {l.aspectMask, l.mipLevel, 1, l.baseArrayLayer, im->layers > 1 ? nz : 1};
    if (c->r.width<=0 || c->r.height<0 || c->r.depth<0 || c->r.zoffset<0 ||
        !dm_transfer_subresource(im->levels,im->layers,l.mipLevel,l.baseArrayLayer,rg.layerCount)) {
        VKRED_ONCE(71, "invalid texture clear subresource"); return;
    }
    uint32_t w=im->w>>l.mipLevel,h=im->h>>l.mipLevel,d=im->d>>l.mipLevel;
    if (!w) w=1;if (!h) h=1;if (!d) d=1;
    uint32_t nx=c->r.width,ny=c->r.height>0?(uint32_t)c->r.height:1;
    int layered=im->layers>1;
    unsigned mask=c->mask&15u;
    const int color=!!(im->aspect&VK_IMAGE_ASPECT_COLOR_BIT);
    const int logical=c->has_view && c->view.set_format ? c->view.format : c->tex->d.format;
    const vkfmt_t *f=color?vk_fmt(logical):NULL;
    if (color && f && !f->compressed && f->vk==im->fmt && logical==c->tex->d.format)
        mask=dm_transfer_clear_mask(mask,clear_native_channels(logical,im->fmt));
    if (!mask) return;
    int mode=dm_transfer_clear_mode(w,h,d,c->r.xoffset,c->r.yoffset,layered?0:c->r.zoffset,
        nx,ny,layered?1:nz,mask);
    if (!mode) { VKRED_ONCE(71,"texture clear outside mip bounds: skipped"); return; }
    if (color && (!f || (f->compressed && !f->dec))) {
        VKRED_ONCE(71,"compressed or unknown texture clear format: skipped"); return;
    }
    int encode=color && ((f->vk==VK_FORMAT_R8G8B8A8_SRGB && im->fmt==VK_FORMAT_R8G8B8A8_UNORM) ||
                         (f->vk==VK_FORMAT_B8G8R8A8_SRGB && im->fmt==VK_FORMAT_B8G8R8A8_UNORM));
    if (!color) {
        rg.aspectMask=transfer_aspects(im);
        mode=dm_depth_clear_mode(mask,mode,rg.aspectMask);
        if (!mode) {VKRED_ONCE(71,"unsupported depth/stencil clear mask: skipped"); return;}
    }
    int scoped=mode==2 || (color && f->vk!=im->fmt && !encode);
    int volume=im->vtype==VK_IMAGE_VIEW_TYPE_3D;
    if (scoped && (volume ? (!color || !(im->cflags&VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT)) : im->d!=1)) {
        VKRED_ONCE(71,"unsupported volume clear: skipped"); return;
    }
    if (scoped && volume) {
        // Only the attachment view uses slice indices. Whole-volume
        // vkCmdClearColorImage still uses array layer zero, count one.
        rg.baseArrayLayer=(uint32_t)c->r.zoffset;rg.layerCount=nz;
    }
    VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, im); vk_img_barrier_all(cb);
    if (color) {
        VkClearColorValue v;
        for (int i=0;i<4;++i) {
            double x=c->is_uint==NVN_CLEAR_TEX_SIGNED?(double)c->c.i[i]:
                c->is_uint?(double)c->c.u[i]:(double)c->c.f[i];
            if (f->is_sint) v.int32[i]=nvn_clear_i32(x);
            else if (f->is_int) v.uint32[i]=nvn_clear_u32(x);
            else v.float32[i]=(float)x;
        }
        if (scoped) {
            VkRect2D rect={{c->r.xoffset,c->r.yoffset},{nx,ny}};
            if (!clear_tex_region(cb,im,f->vk,rg,rect,w,h,mask,v)) {
                VKRED_ONCE(71,"unsupported scoped texture clear: skipped to preserve contents"); return;
            }
            // A scoped operation is never a discard/full-clear dependency.
        } else {
            if (encode) for (int i=0;i<3;++i) {
                float x=fminf(fmaxf(v.float32[i],0.0f),1.0f);
                v.float32[i]=x<=0.0031308f?12.92f*x:1.055f*powf(x,1.0f/2.4f)-0.055f;
            }
            vkCmdClearColorImage(cb,im->img,VK_IMAGE_LAYOUT_GENERAL,&v,1,&rg);
            if (g_pd_state==1 && g_pd_full) surface_clear(im,rg,&(VkClearValue){.color=v});
        }
    } else {
        VkClearDepthStencilValue v = {c->c.f[0], c->c.u[1]};
        if (scoped) {
            VkRect2D rect={{c->r.xoffset,c->r.yoffset},{nx,ny}};
            if (!clear_tex_depth_region(cb,im,rg,rect,v)) {
                VKRED_ONCE(71,"unsupported scoped depth/stencil clear: skipped"); return;
            }
        } else {
            vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &rg);
            if (g_pd_state == 1 && g_pd_full) surface_clear(im, rg, &(VkClearValue){.depthStencil = v});
        }
    }
    // The scoped recorder has synchronized any proven stale alias before
    // recording, but has not yet advanced the writer generation. A partial
    // native clear can preserve a complete baseline certificate, not create
    // one from unknown contents. Whole-channel native clears need no old data.
    int alias_complete=0;
    if (color && !c->has_view && c->r.width>0 && c->r.height>0 && c->r.depth==1) {
        int kind=plain_alias_region_kind(im,l,(VkOffset3D){c->r.xoffset,c->r.yoffset,c->r.zoffset},
            (VkExtent3D){nx,ny,1});
        alias_complete=(!scoped && kind==2 && mask==15) ||
            (scoped && kind && !f->compressed && f->vk==im->fmt && vk_tex_plain_alias_compute_base(im));
    }
    vk_tex_mark_written(im);
    plain_alias_certify_transfer(im,alias_complete);
    vk_img_barrier_all(cb);
}

// ---------------- the record walker ----------------
static int rt_same(const p_set_rt *r) {   // the targets the open pass draws into already
    int n = r->n > 8 ? 8 : r->n; if (n != S.rt_n) return 0;
    for (int i = 0; i < n; i++) {
        int has = r->color[i] != NULL && r->color[i]->magic == MAGIC('T', 'E', 'X', 0);
        if (has != S.rt_has_col[i] || (has && memcmp(r->color[i], &S.rt_col[i], sizeof S.rt_col[i]))) return 0;
        if (r->has_cview[i] != S.rt_has_cview[i] || (r->has_cview[i] && memcmp(&r->cview[i], &S.rt_cview[i], sizeof S.rt_cview[i]))) return 0;
    }
    int hd = r->depth != NULL && r->depth->magic == MAGIC('T', 'E', 'X', 0);
    if (hd != S.rt_has_dep || (hd && memcmp(r->depth, &S.rt_dep, sizeof S.rt_dep))) return 0;
    if (r->has_dview != S.rt_has_dview || (r->has_dview && memcmp(&r->dview, &S.rt_dview, sizeof S.rt_dview))) return 0;
    return 1;
}
static void set_rt(const p_set_rt *r) {
    if (g_x_tracepass == -2) {   // (DM_VK_TRACE_PASS=-2 lists the render target changes too: each target's serial and memory)
        char t[512]; int o = 0; for (int i = 0; i < r->n && i < 8 && o < 400; i++) { const tex_t *c = r->color[i]; o += snprintf(t + o, sizeof t - (size_t)o, " c%d %s", i, c && c->magic == MAGIC('T', 'E', 'X', 0) ? "" : "-");
            if (c && c->magic == MAGIC('T', 'E', 'X', 0)) o += snprintf(t + o, sizeof t - (size_t)o, "#%llu@%p", (unsigned long long)c->serial, (void *)c->mem); }
        const tex_t *d = r->depth; VKLOG("--- set targets:%s depth %s#%llu@%p%s", t, d && d->magic == MAGIC('T', 'E', 'X', 0) ? "" : "(none) ", d ? (unsigned long long)d->serial : 0ull, d ? (void *)d->mem : NULL,
                                         S.pass_open && !g_x_nokeep && rt_same(r) ? " (the same: the pass goes on)" : ""); }
    if (S.pass_open && !g_x_nokeep && rt_same(r)) { g_vkst.rt_kept++; return; }   // the same targets again (Unity sets them before many draws): the pass goes on
    vk_end_pass();
    S.rt_n = r->n > 8 ? 8 : r->n;
    memset(S.rt_has_col, 0, sizeof S.rt_has_col);
    for (int i = 0; i < S.rt_n; i++) {
        S.rt_has_col[i] = r->color[i] != NULL && r->color[i]->magic == MAGIC('T', 'E', 'X', 0); if (S.rt_has_col[i]) S.rt_col[i] = *r->color[i];
        S.rt_bad[i] = r->color[i] && !S.rt_has_col[i] ? r->color[i]->magic | 1u : 0;
        S.rt_has_cview[i] = r->has_cview[i]; if (r->has_cview[i]) S.rt_cview[i] = r->cview[i];
    }
    S.rt_has_dep = r->depth != NULL && r->depth->magic == MAGIC('T', 'E', 'X', 0); if (S.rt_has_dep) S.rt_dep = *r->depth;
    S.rt_has_dview = r->has_dview; if (r->has_dview) S.rt_dview = r->dview;
}
static void bind_handles_rec(uint32_t op, const void *a) {
    p_bind_handles tmp; const p_bind_handles *b = bind_rec(op, a, &tmp);
    if (b->n < 0 || b->n > 32 || b->first < 0 || b->first >= 256) return;
    uint64_t deferred[32]; const uint64_t *handles = b->h;
    if (b->defer && b->src && b->n > 0) {
        if (g_rs_replay && vk_rs_cache_has_scaled() && !vk_rs_preflight_buffer(b->src,8ull*(unsigned)b->n))
            resolution_restore_before_recording();
        // Refresh raw guest handles in scratch; direct and deferred binds
        // share the same resolution path below.
        memcpy(deferred, (const void *)(uintptr_t)b->src, 8 * (size_t)b->n);
        handles = deferred;
    }
    int st = b->stage; if (st < 0 || st > 5) return;
    for (int i = 0; i < b->n; i++) {
        int slot = b->first + i;
        uint64_t *d = NULL, *q = NULL;
        uint32_t *raw = NULL;
        int tb=S.pool_tex_base, sb=S.pool_samp_base;
        uint64_t handle=handles[i];
        if (op == OP_BIND_TEX || op == OP_BIND_TEX1) { if (slot < 256) { d = &S.tex[st][slot]; raw = &S.raw_tex[st][slot]; q = &S.tex_sseq[st][slot]; } }
        else if (op == OP_BIND_SAMP) { if (slot < 128) { d = &S.samp[st][slot]; raw = &S.raw_samp[st][slot]; q = &S.samp_sseq[st][slot]; tb=0; handle &= 0xfff00000u; } }
        else if (op == OP_BIND_IMG) { if (slot < 32) { d = &S.img[st][slot]; raw = &S.raw_img[st][slot]; sb=0; handle &= 0xfffffu; } }
        if (d && (vk_pool_bind_slot(raw,d,handle,tb,sb) || (q && *q != b->sseq))) {
            if (q) *q=b->sseq;
            g_bind_gen[st]++;
        }
    }
}
uint32_t g_sub_ops[64];   // record ops replayed in the open submission, by op (logged when the driver refuses it)
#include "gfx_vk_resolution_scope.inc"
int vk_rs_scope_cross_submission_active(void) {
    int keep=g_rs_scope_end!=NULL || g_rs_scope_window_pin;
    g_rs_scope_window_pin=0;
    return keep;
}
void mtl_exec_rest(const uint64_t *h,int n) {
    if (!g_rs_scopes) return;
    g_rs_scope_rest=h;g_rs_scope_rest_n=n>0?(unsigned)n:0;
    if (!h && g_rs_scope_end) die("[vk] resolution: certified submission did not close");
}
static void exec_ops(const uint8_t *p);
// DM_VK_PROF=1 (start-up): a 1 ms CPU-time timer on the replay thread samples where it is; every 20 s the most frequent places are logged: offsets in this library,
// time in other libraries charged to the first caller of ours ("via:"), or with =2 the place itself (libc, the driver). Resolve offsets with llvm-symbolizer
// on the debug build's libdmhost.so. Simpleperf is refused on retail devices; this found the command pool resets and render pass begins that took half the replay
#include <signal.h>
#include <sys/syscall.h>
static _Atomic uint64_t g_prof_pc[16384], g_prof_leaf[16384], g_prof_lr[16384], g_prof_st[16384][6]; static _Atomic uint32_t g_prof_n; static uintptr_t g_prof_lo, g_prof_hi;   // this library's text, for the first frame of ours
static void prof_sig(int sig, siginfo_t *si, void *ucv) { (void)sig; (void)si; ucontext_t *u = ucv; uint64_t pc = u->uc_mcontext.pc;
    if (pc < g_prof_lo || pc >= g_prof_hi) {   // outside this library: charge it to our first caller on the frame chain (marked with bit 63)
        uint64_t lr = u->uc_mcontext.regs[30] & 0x7fffffffffull, fp = u->uc_mcontext.regs[29], sp = u->uc_mcontext.sp, c = 0;
        if (lr >= g_prof_lo && lr < g_prof_hi) c = lr;
        for (int k = 0; k < 12 && !c && fp && !(fp & 7) && fp >= sp && fp - sp < 0x400000; k++) { uint64_t r = ((const uint64_t *)(uintptr_t)fp)[1] & 0x7fffffffffull; if (r >= g_prof_lo && r < g_prof_hi) c = r; fp = ((const uint64_t *)(uintptr_t)fp)[0]; }
        if (c) pc = c | (1ull << 63); }
    uint32_t i = atomic_fetch_add(&g_prof_n, 1); if (i < 16384) { atomic_store(&g_prof_pc[i], pc); atomic_store(&g_prof_leaf[i], u->uc_mcontext.pc); atomic_store(&g_prof_lr[i], u->uc_mcontext.regs[30]);
        uint64_t fp = u->uc_mcontext.regs[29], sp = u->uc_mcontext.sp;   // the frame chain's return addresses (DM_VK_PROF_OUT)
        for (int k = 0; k < 6; k++) { uint64_t r = 0; if (fp && !(fp & 7) && fp >= sp && fp - sp < 0x400000) { r = ((const uint64_t *)(uintptr_t)fp)[1] & 0x7fffffffffull; fp = ((const uint64_t *)(uintptr_t)fp)[0]; } else fp = 0; atomic_store(&g_prof_st[i][k], r); } } }
static void prof_tick(void) {
    // armed by the first DM_VK_PROF=1 it sees, read every 64 frames: a ctl.txt env line can start it after loading (Xenoblade Chronicles 3 crashed loading a save with it on from start-up)
    static int on; static unsigned chk; static uint64_t last; if (!on && !(chk++ & 63)) { const char *e = getenv("DM_VK_PROF"); on = e && atoi(e);
        if (on) { Dl_info d0; if (dladdr((void *)prof_tick, &d0)) { g_prof_lo = (uintptr_t)d0.dli_fbase; g_prof_hi = g_prof_lo + 0x4000000; }
            struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = prof_sig; sa.sa_flags = SA_SIGINFO | SA_RESTART; sigaction(SIGPROF, &sa, NULL);
            // DM_VK_PROF_TID=<tid>: sample that thread of the process instead (its CPU-time clock; e.g. the game's main thread), and DM_VK_PROF_OUT=<file>: append the raw samples (leaf pc, lr) there
            const char *tt = getenv("DM_VK_PROF_TID"); pid_t tid = tt && atoi(tt) > 0 ? (pid_t)atoi(tt) : (pid_t)syscall(SYS_gettid);
            clockid_t clk = tt && atoi(tt) > 0 ? (clockid_t)((~(unsigned)tid << 3) | 6) : CLOCK_THREAD_CPUTIME_ID;   // Linux MAKE_THREAD_CPUCLOCK(tid, CPUCLOCK_SCHED)
            struct sigevent ev; memset(&ev, 0, sizeof ev); ev.sigev_notify = SIGEV_THREAD_ID; ev.sigev_signo = SIGPROF; ev._sigev_un._tid = tid;
            timer_t tm; if (!timer_create(clk, &ev, &tm)) { struct itimerspec it = {{0, 1000000}, {0, 1000000}}; timer_settime(tm, 0, &it, NULL); VKLOG("[prof] sampling thread %d every 1 ms of its CPU time", (int)tid); } else VKLOG("[RED] [prof] timer_create for thread %d failed", (int)tid); } }
    if (!on) return; uint64_t now = tnow(); if (!last) last = now; if (now - last < 20000000000ull) return; last = now;
    if (g_config_submissions) {
        VKLOG("[prof] replay configuration: %llu ns across %llu submissions (%llu option reloads)",
              (unsigned long long)g_config_ns, (unsigned long long)g_config_submissions,
              (unsigned long long)g_config_reads);
        g_config_ns = g_config_reads = g_config_submissions = 0;
    }
    uint32_t n = atomic_exchange(&g_prof_n, 0); if (n > 16384) n = 16384;
    { const char *po = getenv("DM_VK_PROF_OUT"); FILE *pf = po ? fopen(po, "ab") : NULL;
      if (pf) { for (uint32_t i = 0; i < n; i++) { uint64_t v[8] = {atomic_load(&g_prof_leaf[i]), atomic_load(&g_prof_lr[i])}; for (int k = 0; k < 6; k++) v[2 + k] = atomic_load(&g_prof_st[i][k]); fwrite(v, sizeof v, 1, pf); } fclose(pf); } }
    Dl_info di; uintptr_t base = dladdr((void *)prof_tick, &di) ? (uintptr_t)di.dli_fbase : 0;
    static uint64_t pcs[16384]; static uint32_t cnt[16384]; int np = 0;
    static int leaves = -1; if (leaves < 0) { const char *e = getenv("DM_VK_PROF"); leaves = e && atoi(e) == 2; }   // DM_VK_PROF=2: where the time is, not who called
    for (uint32_t i = 0; i < n; i++) { uint64_t pc = atomic_load(leaves ? &g_prof_leaf[i] : &g_prof_pc[i]); int k = 0; for (; k < np; k++) if (pcs[k] == pc) break; if (k == np) { pcs[np] = pc; cnt[np++] = 0; } cnt[k]++; }
    char line[4000]; int o = snprintf(line, sizeof line, "[prof] %u samples, top pcs (library offset:count):", n);
    for (int t = 0; t < 40 && o < (int)sizeof line - 40; t++) { int b = -1; for (int k = 0; k < np; k++) if (cnt[k] && (b < 0 || cnt[k] > cnt[b])) b = k; if (b < 0) break;
        uint64_t pc = pcs[b]; Dl_info d2;
        if (pc >> 63) o += snprintf(line + o, sizeof line - o, " via:%llx:%u", (unsigned long long)((pc & ~(1ull << 63)) - base), cnt[b]);
        else if (pc - base < 0x10000000) o += snprintf(line + o, sizeof line - o, " %llx:%u", (unsigned long long)(pc - base), cnt[b]);
        else if (dladdr((void *)(uintptr_t)pc, &d2) && d2.dli_fname) o += snprintf(line + o, sizeof line - o, " %s(%s)+%llx:%u", strrchr(d2.dli_fname, '/') ? strrchr(d2.dli_fname, '/') + 1 : d2.dli_fname, d2.dli_sname ? d2.dli_sname : "?", (unsigned long long)(pc - (uintptr_t)(d2.dli_saddr ? d2.dli_saddr : d2.dli_fbase)), cnt[b]);
        else o += snprintf(line + o, sizeof line - o, " ?%llx:%u", (unsigned long long)pc, cnt[b]);
        cnt[b] = 0; }
    VKLOG("%s", line);
}
// Like ns_exec, these intervals belong to the serialized replay owner.
static vk_replay_cpu g_active_replay_cpu;
static int64_t replay_cpu_clock(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts))return -1;
    return (int64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}
int vk_replay_cpu_source_take(uint64_t epoch,uint64_t *ns) {
    return vk_replay_cpu_take(&g_active_replay_cpu,epoch,ns);
}
void mtl_exec(const uint8_t *p) {   // timed at the top level only (OP_CALL nests)
    static int depth;
    uint64_t t0=0,epoch=0;
    int64_t cpu_start=-1;
    if(!depth){
        t0=tnow();epoch=dm_front_lifecycle_epoch();cpu_start=replay_cpu_clock();
    }
    depth++;if(depth==1)prof_tick();
    exec_ops(p);
    if(!--depth){
        int64_t cpu_end=replay_cpu_clock();
        g_vkst.ns_exec+=tnow()-t0;
        vk_replay_cpu_add(&g_active_replay_cpu,epoch,dm_front_lifecycle_epoch(),cpu_start,cpu_end);
    }
}
extern void nvn_trace_replay_sync(uint64_t token, uint64_t fence, int wait);
extern void nvn_trace_replay_event(uint64_t address, uint32_t mode, uint32_t value,
                                  uint64_t fence, int wait);
static void exec_ops(const uint8_t *p) {
    while (!vk_replay_failure()) {
        op_hdr h; memcpy(&h, p, sizeof h);
        if (h.op < 64) g_sub_ops[h.op]++;
        static uint64_t skip = ~0ull; if (skip == ~0ull) { skip = 0; const char *e = getenv("DM_VK_SKIP_OPS"); for (const char *q = e; q && *q;) { char *n; long v = strtol(q, &n, 10); if (n == q) break; if (v > 0 && v < 64) skip |= 1ull << v; q = *n ? n + 1 : n; } }   // debugging: record ops not replayed
        if (h.op < 64 && h.op > 3 && (skip >> h.op & 1)) { p += h.size; continue; }
        const uint8_t *a = p + 8;
        if (g_rs_scope_end==p && g_rs_scope_overwrite) {
            // The complete next clear sequence has already been proved.
            // Close before replaying the clear that starts the next lifetime.
            rs_scope_close();
        }
        switch (h.op) {
        case OP_END:
            if (g_rs_scope_end) {
                if (!g_rs_scope_crossed || !g_rs_scope_rest_n) die("[vk] resolution: certified scope did not close");
                g_rs_scope_crossed--;
            }
            return;
        case OP_BEGIN: break;
        case OP_JUMP: { const uint8_t *t; memcpy(&t, a, 8); p = t; continue; }
        case OP_CALL: { uint64_t t; memcpy(&t, a, 8); if (g_rs_scopes) g_rs_scope_nested++; exec_ops((const uint8_t *)(uintptr_t)t); if (g_rs_scopes) g_rs_scope_nested--; break; }
        case OP_TRACE_WAIT_SYNC: {
            uint64_t token;
            memcpy(&token, a, 8);
            nvn_trace_replay_sync(token, mtl_last_fence() + 1, 1);
            break;
        }
        case OP_TRACE_WAIT_EVENT: {
            uint64_t address;
            uint32_t mode, value;
            memcpy(&address, a, 8);
            memcpy(&mode, a + 8, 4);
            memcpy(&value, a + 12, 4);
            nvn_trace_replay_event(address, mode, value, mtl_last_fence() + 1, 1);
            break;
        }
        case OP_SIGNAL_EVENT: { volatile uint32_t *val; uint32_t m, v; memcpy(&val, a, 8); memcpy(&m, a + 8, 4); memcpy(&v, a + 12, 4);
            if (g_rs_replay && vk_rs_cache_has_scaled() &&
                !vk_rs_preflight_buffer((uintptr_t)val,4)) resolution_restore_before_recording();
            nvn_trace_replay_event((uintptr_t)val, m, v, mtl_last_fence() + 1, 0);
            mtl_sub_event(val, m, v); break; }
        case OP_REPORT_COUNTER: { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, a + 8, 8);
            if (g_rs_replay && vk_rs_cache_has_scaled() &&
                !vk_rs_preflight_buffer(ad,16)) resolution_restore_before_recording();
            if (DM_GAME_RENDER_COND) rc_note(ad, t == 0 || t == 0x10 ? 1 : 2); if (g_x_tracepass == -2) VKLOG("--- report counter type %#llx to %#llx", (unsigned long long)t, (unsigned long long)ad); mtl_sub_counter(ad, (uint32_t)t); break; }
        case OP_RESET_COUNTER: break;
        case OP_FENCE_SYNC: { uint64_t token; memcpy(&token, a, 8);
            if (sync_replay_fence(token, mtl_last_fence() + 1))
                nvn_trace_replay_sync(token, mtl_last_fence() + 1, 0);
            else { static int n; if (n++ < 4) VKLOG("fence on retired sync token %llu skipped", (unsigned long long)token); }
            break; }
        // (DM_VK_TRACE_PASS=-2 lists the buffer writes too: copies, clears and uniform updates, by address)
        case OP_COPY_B2B: { uint64_t s_, d, n; memcpy(&s_, a, 8); memcpy(&d, a + 8, 8); memcpy(&n, a + 16, 8);
            if (n && g_rs_replay && vk_rs_cache_has_scaled() &&
                (!resolution_raw_span(s_,n,0) || !resolution_raw_span(d,n,0))) resolution_restore_before_recording();
            mtl_sub_copy(s_, d, n);
            if (g_x_tracepass == -2 || mdi_log_now()) VKLOG("--- copy %#llx → %#llx, %llu bytes, after pass %d", (unsigned long long)s_, (unsigned long long)d, (unsigned long long)n, g_sub_pass - 1); break; }
        case OP_CLEAR_BUF: { const p_clear_buf *c = (const p_clear_buf *)a;
            if (c->size && g_rs_replay && vk_rs_cache_has_scaled() &&
                !resolution_raw_span(c->addr,c->size,0)) resolution_restore_before_recording();
            mtl_sub_fill(c->addr, c->size, c->value);
            if (g_x_tracepass == -2 || mdi_log_now()) VKLOG("--- buffer clear %#llx, %llu bytes to %#x, after pass %d", (unsigned long long)c->addr, (unsigned long long)c->size, c->value, g_sub_pass - 1); break; }
        case OP_UPDATE_UB: { uint64_t d, n; memcpy(&d, a, 8); memcpy(&n, a + 8, 8);
            if (n && g_rs_replay && vk_rs_cache_has_scaled() &&
                !resolution_raw_span(d,n,0)) resolution_restore_before_recording();
            vk_sub_update(d, a + 16, n);
            if (g_x_tracepass == -2) VKLOG("--- uniform update %#llx, %llu bytes, after pass %d", (unsigned long long)d, (unsigned long long)n, g_sub_pass - 1); break; }
        case OP_SET_RT: set_rt((const p_set_rt *)a); break;
        case OP_RS_DISCARD: {
            if (g_rs_scope_end) {
                if (p==g_rs_scope_end) {
                    rs_scope_close();
                }
                break;
            }
            if (g_rc_skip || !g_rs_replay || !vk_rs_cache_has_scaled()) break;
            int i=((const p_rs_discard *)a)->index;
            const tex_t *t=NULL;
            const view_t *v=NULL;
            if (i==-1 && S.rt_has_dep) { t=&S.rt_dep;v=S.rt_has_dview?&S.rt_dview:NULL; }
            else if (i>=0 && i<8 && i<S.rt_n && S.rt_has_col[i]) { t=&S.rt_col[i];v=S.rt_has_cview[i]?&S.rt_cview[i]:NULL; }
            if (t && nx_rs_view_equivalent(t,v)) {
                nx_rs_draw_extent ext;
                if (vk_rs_preflight_view(t,NULL,1,&ext)==1) {
                    vk_end_pass();
                    (void)vk_rs_discard_target(t);
                }
            }
            break; }
        case OP_CLEAR_COLOR: case OP_CLEAR_DS:
            if (g_rc_skip) break;
            // A new lifetime can start on targets that are still bound,
            // including bindings inherited from an earlier submission.
            if (g_rs_scopes && g_rs_frame.target!=100 && !skip &&
                !g_rs_scope_nested && !g_rs_scope_end && S.pass_open!=2)
                rs_scope_try_begin(p);
            if (h.op == OP_CLEAR_COLOR) clear_color((const p_clear_color *)a);
            else clear_ds((const p_clear_ds *)a);
            break;
        case OP_VIEWPORTS: { const p_viewports *v = (const p_viewports *)a; for (int i = 0; i < v->n && v->first + i < 16; i++) memcpy(S.vp[v->first + i], v->v[i], 16); break; }
        case OP_SCISSOR: S.sc = *(const p_scissor *)a; S.sc_set = 1; break;
        case OP_DEPTH_RANGE: { const p_depth_range *d = (const p_depth_range *)a; S.dnear = d->n; S.dfar = d->f; break; }
        case OP_BIND_PROGRAM: if (g_rs_scope_end) rs_scope_replay_program(p); else bind_program((const p_bind_program *)a); break;
        case OP_BIND_STATE: { const p_bind_state *s = (const p_bind_state *)a;
            switch (s->kind) {
            case 0: { blend_st b; memcpy(&b, s->bytes, sizeof b); if (b.target < 8) S.blend[b.target] = b; break; }
            case 1: memcpy(&S.color, s->bytes, sizeof S.color); break;
            case 2: { chmask_st mask;memcpy(&mask,s->bytes,sizeof mask);bind_chmask(mask.mask);break; }
            case 3: memcpy(&S.ms, s->bytes, sizeof S.ms); break;
            case 4: memcpy(&S.poly, s->bytes, sizeof S.poly); break;
            case 5: memcpy(&S.ds, s->bytes, sizeof S.ds); break;
            }
            break; }
        case OP_BIND_VATTR: { const p_bind_vattr *v = (const p_bind_vattr *)a; memset(S.vattr, 0, sizeof S.vattr); for (int i = 0; i < v->n && i < 16; i++) S.vattr[v->first + i] = v->st[i]; break; }
        case OP_BIND_VSTREAM: { const p_bind_vstream *v = (const p_bind_vstream *)a; for (int i = 0; i < v->n && v->first + i < 16; i++) S.vstream[v->first + i] = v->st[i]; break; }
        case OP_BIND_VBUF: { const p_bind_vbuf *v = (const p_bind_vbuf *)a; for (int i = 0; i < v->n && v->first + i < 16; i++) S.vbuf[v->first + i] = v->r[i]; break; }
        case OP_BIND_UBO: { const p_bind_buf *b = (const p_bind_buf *)a; if (b->stage >= 0 && b->stage < 6 && b->index >= 0 && b->index < 16 && memcmp(&S.ubo[b->stage][b->index], b, sizeof *b)) { S.ubo[b->stage][b->index] = *b; g_ubo_gen[b->stage]++; g_ubo_reg_gen[b->stage][b->index]++; } break; }
        case OP_BIND_SSBO: { const p_bind_buf *b = (const p_bind_buf *)a; if (b->stage >= 0 && b->stage < 6 && b->index >= 0 && b->index < 16 && memcmp(&S.ssbo[b->stage][b->index], b, sizeof *b)) { S.ssbo[b->stage][b->index] = *b; g_bind_gen[b->stage]++; } break; }
        case OP_BIND_TEX: case OP_BIND_SAMP: case OP_BIND_IMG: case OP_BIND_TEX1: bind_handles_rec(h.op, a); break;
        case OP_STENCIL: { const p_stencil *s = (const p_stencil *)a;
            for (int f = 0; f < 2; f++) if (s->face & (1 << f)) { if (s->which == 0) S.smask[f] = s->value_mask; else if (s->which == 1) S.swmask[f] = s->mask; else S.sref[f] = s->ref; }
            break; }
        case OP_POLY_OFFSET: S.pofs = *(const p_poly_offset *)a; break;
        case OP_BLEND_COLOR: memcpy(S.blendc, ((const p_blend_color *)a)->rgba, 16); break;
        case OP_DEPTH_BOUNDS: {
            S.bounds = *(const p_depth_bounds *)a;
            if (S.bounds.enable && (!V.has_depth_bounds ||
                !(S.bounds.n >= 0 && S.bounds.n <= 1 && S.bounds.f >= 0 && S.bounds.f <= 1))) {
                VKRED_ONCE(180, "enabled NVN depth bounds unavailable (device support %d, range %.5g..%.5g)",
                    V.has_depth_bounds, S.bounds.n, S.bounds.f);
                S.bounds.enable = 0;
            }
            break;
        }
        case OP_DEPTH_CLAMP: S.depth_clamp = ((const p_depth_clamp *)a)->on; break;
        case OP_RAST_DISCARD: S.rast_discard = ((const p_rast_discard *)a)->on; break;
        case OP_PRIM_RESTART: S.prim_restart = ((const p_prim_restart *)a)->on; break;
        case OP_DRAW: { if (g_rc_skip) break; p_draw t; draw(draw_rec(a, h.size, &t)); break; }
        case OP_DRAW_IDX: { if (g_rc_skip) break; p_draw_idx t; draw_idx(draw_idx_rec(a, h.size, &t)); break; }
        case OP_DISPATCH: {
            const p_dispatch *d=(const p_dispatch *)a;
            if (g_rs_scopes && g_rs_frame.target!=100 && !skip && !g_rs_scope_nested && !g_rs_scope_end)
                rs_scope_try_compute_begin(p,d);
            uint32_t groups[3];
            if (g_rs_scope_end && rs_scope_physical_dispatch(d,groups)) {
                p_dispatch physical=*d;
                physical.x=(int32_t)groups[0];physical.y=(int32_t)groups[1];physical.z=(int32_t)groups[2];
                g_rs_compute_fill_active=1;
                dispatch(&physical);
                g_rs_compute_fill_active=0;
            } else dispatch(d);
            break; }
        case OP_BARRIER: {   // the pass ends at every barrier: kept across XC3's fragment- and primitive-order barriers (0x1 0x2 0x4) its characters drew torn in some frames
            int32_t bits = *(const int32_t *)a;
            if (g_x_listpasses) VKLOG("    barrier %#x%s", bits, g_order_keep && S.pass_open == 1 && !(bits & ~0x7) ? " (order only: decided at the next draw)" : "");
            // Upstream 4032aba81. Even an order-only barrier can protect
            // earlier dispatches or indirect data. There is no Vulkan pass
            // yet, so order those writes here without running a clear-only
            // pass and reloading its targets. Preserve special writebacks.
            if (S.pass_open == 2 && (!(bits & ~0x7) ||
                (!(bits & ~0x7f) && !deferred_clear_needs_store()))) {
                vk_img_barrier_all(vk_cmd());
                g_order_pending = 0;
                break;
            }
            if (g_order_keep && S.pass_open == 1 && !(bits & ~0x7)) { g_order_pending = 1; break; }   // (g_order_keep)
            vk_end_pass(); vk_img_barrier_all(vk_cmd()); g_order_pending = 0; break; }
        case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: {
            const p_set_pool *sp = (const p_set_pool *)a; int tex=h.op==OP_SET_TEX_POOL;
            int base = nvn_pool_record_base(sp,tex,nvn_dpool_base);
            if (pool_rebase_state(&S,tex,base))
                for (unsigned st=0; st<6; ++st) ++g_bind_gen[st];
            break; }
        case OP_COPY_STRIDE: { const p_copy_stride *c = (const p_copy_stride *)a; if (c->image) S.image_stride = c->stride; else S.row_stride = c->stride; break; }
        case OP_COPY_B2T: case OP_COPY_T2B: {
            const p_copy_b2t *c=(const p_copy_b2t *)a;
            // Buffer-image pitch/format and packed conversions may change the
            // range. Until an exact span is available use the chunk tail.
            if (g_rs_replay && vk_rs_cache_has_scaled() &&
                !resolution_raw_span(c->src,0,1)) resolution_restore_before_recording();
            copy_b2t(c,h.op==OP_COPY_B2T); break; }
        case OP_COPY_T2T: copy_t2t((const p_copy_t2t *)a); break;
        case OP_CLEAR_TEX: clear_tex((const p_clear_tex *)a); break;
        case OP_RENDER_COND: {
            const p_render_cond *rc=(const p_render_cond *)a;
            if (rc->mode<2 && g_rs_replay && vk_rs_cache_has_scaled() &&
                !vk_rs_preflight_buffer(rc->addr,24)) resolution_restore_before_recording();
            render_cond(rc); break; }   // recorded only with the profile key render_cond (hle_nvn.c)
        case OP_DRAW_TF: if (!g_rc_skip) draw_tf((const p_draw_tf *)a); break;
        case OP_TF_BIND: { const p_tf_bind *b = (const p_tf_bind *)a; if (b->index >= 0 && b->index < 4) g_tf[b->index] = *b; break; }
        case OP_TF_STATE: if (g_rs_replay && vk_rs_cache_has_scaled()) resolution_restore_before_recording();
            if (!V.has_xfb) VKRED_ONCE(80, "transform feedback: the device has none, its draws write nothing"); tf_state((const p_tf_state *)a); break;
        case OP_VP_SWIZZLE: { const p_vp_swizzle *b = (const p_vp_swizzle *)a; memcpy(S.vp_sw[b->first], b->sw, 4 * (size_t)b->n); break; }
        default: VKRED_ONCE(82, "unknown record op %u", h.op); break;
        }
        p += h.size;
    }
}
