// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2025 lsfg-vk
// SPDX-License-Identifier: GPL-3.0-or-later

// Lossless Scaling frame generation (LSFG) for the Vulkan replay, ported to C for Banana Native from Eden (src/video_core/frame_gen, src/video_core/renderer_vulkan/present/
// frame_gen*, lsfg_*), which builds on lsfg-vk. This folder is GPL-3.0-or-later (LICENSE.md here), the same terms as the rest of the tree; an APK built with it (NX_LSFG, the default) is GPL-3.0-or-later as a whole.
// The shaders come from the user's own Lossless.dll at run time: never bundled.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

// ---------- The DLL (lsfg_dll.c) ----------
enum { LSFG_OK, LSFG_NOT_INSTALLED, LSFG_UNREADABLE, LSFG_NOT_PE, LSFG_MISSING_SHADERS, LSFG_TRANSLATION_FAILED };
enum { LSFG_SH_MIPMAPS = 255, LSFG_SH_GENERATE = 256, LSFG_NATIVE_FP16_OFFSET = 49, LSFG_NMODULES = 25 };
// The performance shader set (the only one Eden uses): alpha 290..293, beta 298..302, gamma 280, 282..285, delta 280, 286..289, 281, 294..297
typedef struct { uint32_t id, nwords; uint32_t *words; } lsfg_module;
typedef struct { int n; lsfg_module m[LSFG_NMODULES]; } lsfg_modules;
int lsfg_dll_load(const char *path, lsfg_modules *out);   // LSFG_OK: out holds the 25 modules, bindings renumbered (lsfg_modules_free)
int lsfg_dll_validate(const char *path);
void lsfg_modules_free(lsfg_modules *m);
const lsfg_module *lsfg_module_get(const lsfg_modules *m, uint32_t id);
const char *lsfg_status_name(int status);

// ---------- The pacer (lsfg_pacer.c): how many frames to generate for the next game frame ----------
typedef struct {
    double last_frame, stable_until, probe_until, next_probe, deficit_since;   // seconds (CLOCK_MONOTONIC); 0 = unset
    float smoothed_interval, output_credit, probe_base_rate, unloaded_base_rate;
    size_t issued, probe_previous_limit, limit; uint32_t probe_failures;
    double below_since;   // decoupled: since when the base has been under min_base while generating (0 = not)
    float min_base;       // the floor (DM_LSFG_MIN_FPS, default 30; 0 = none): a decoupled game's own rate must not fall under it because of the generation
    int decoupled;        // the game's speed follows its measured rate (not only held by a limiter): a slower base does not slow the game down
    int fixed_base;
    int base_blocked;
    double base_deficit_since, base_healthy_since;
    unsigned fixed_rewarm;
    float fixed_rewarm_interval;
    int mode_target;      // the target rate the plan was made for (-1 = none yet): a change starts the plan afresh
} lsfg_pacer;
typedef struct { size_t generations; int warm; } lsfg_plan;
// multiplier 2..4 (images per game frame with target_rate 0), target_rate 0 or the output rate to hold (the multiplier then follows it)
lsfg_plan lsfg_pacer_plan(lsfg_pacer *p, size_t capacity, int multiplier, int target_rate, double now);
void lsfg_pacer_reset(lsfg_pacer *p);
void lsfg_pacer_resume(lsfg_pacer *p, double now);

// ---------- The chain (lsfg_chain.c), Vulkan; needs the replay's device (vka.h) ----------
#ifdef VK_VERSION_1_0
#include "lsfg_graph_budget.h"
enum { LSFG_MOTION_SLOTS = 3, LSFG_MAX_GENERATIONS = 3, LSFG_GENERATION_SLOTS = LSFG_MAX_GENERATIONS * (LSFG_MAX_GENERATIONS + 1) / 2 };
typedef struct lsfg_chain lsfg_chain;
// The chain for frames of extent ext (RGBA8 UNORM inputs); flow_scale 0.25..1 is the optical flow's resolution. outs[g] are the images generation g writes (storage, RGBA8)
// Build a private graph without submitting or waiting. External outputs
// must outlive all graph consumers. byte_limit covers private VkDeviceMemory.
lsfg_chain *lsfg_chain_build(const lsfg_modules *mods,VkExtent2D ext,float flow_scale,
        const VkImageView out_views[LSFG_MAX_GENERATIONS],uint64_t byte_limit);
// Cooperative worker cancellation between driver calls. The token is borrowed
// only for construction; a completed graph never retains it.
lsfg_chain *lsfg_chain_build_cancelable(const lsfg_modules *mods,VkExtent2D ext,float flow_scale,
        const VkImageView out_views[LSFG_MAX_GENERATIONS],uint64_t byte_limit,const atomic_int *cancel);
// Query actual image/buffer requirements without allocating device memory.
int lsfg_chain_measure(VkExtent2D ext,float flow_scale,lsfg_graph_budget *requirements,const atomic_int *cancel);
lsfg_chain *lsfg_chain_build_reserved(const lsfg_modules *mods,VkExtent2D ext,float flow_scale,
        const VkImageView out_views[LSFG_MAX_GENERATIONS],const lsfg_graph_budget *reservation,const atomic_int *cancel);
uint64_t lsfg_chain_bytes(const lsfg_chain *c);
uint64_t lsfg_chain_heap_bytes(const lsfg_chain *c,unsigned heap);
// Record exactly once per successful initialization submission, before use.
void lsfg_chain_record_init(const lsfg_chain *c,VkCommandBuffer cb);
void lsfg_chain_free(lsfg_chain *c);   // the GPU must be done with it
VkImage lsfg_chain_input(lsfg_chain *c, uint64_t count);   // the image game frame count is copied into (GENERAL layout)
// Seed one real input's mip/alpha history, without beta/generation or output writes.
VkDescriptorSet lsfg_chain_motion(lsfg_chain *c,unsigned slot,VkImageView view,int native);
void lsfg_chain_seed_motion(lsfg_chain *c,VkCommandBuffer cb,uint64_t count,VkDescriptorSet motion);
void lsfg_chain_seed(lsfg_chain *c,VkCommandBuffer cb,uint64_t count);
void lsfg_chain_shared(lsfg_chain *c, VkCommandBuffer cb, uint64_t count);
void lsfg_chain_shared_timed(lsfg_chain *c, VkCommandBuffer cb, uint64_t count, VkQueryPool queries, uint32_t mip_end, VkDescriptorSet motion);
void lsfg_chain_generate_timed(lsfg_chain *c, VkCommandBuffer cb, uint64_t count, size_t ngen, size_t gen, VkQueryPool queries, uint32_t refine_end);                            // after the copy: mipmaps, alpha, beta of frame count
void lsfg_chain_generate(lsfg_chain *c, VkCommandBuffer cb, uint64_t count, size_t ngen, size_t gen);  // generation gen of ngen between frames count - 1 and count, into outs[gen]
#endif
