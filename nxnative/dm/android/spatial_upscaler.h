#pragma once
#include <stdint.h>

// Stable settings.txt values. Value 4 was Auto and is no longer selectable.
enum spatial_mode { SP_NATIVE, SP_BILINEAR, SP_FSR1, SP_SGSR1, SP_LEGACY_AUTO, SP_SGSR2 };

static inline int spatial_mode_valid(int mode) {
    return (mode >= SP_NATIVE && mode <= SP_SGSR1) || mode == SP_SGSR2;
}

static inline int spatial_mode_restore(int mode) {
    return mode == SP_LEGACY_AUTO ? SP_SGSR2 : mode;
}

static inline int spatial_mode_next(int mode) {
    if (mode >= SP_NATIVE && mode < SP_SGSR1) return mode + 1;
    return mode == SP_SGSR1 ? SP_SGSR2 : SP_NATIVE;
}

static inline const char *spatial_mode_name(int mode) {
    static const char *const names[] = {"None", "Bilinear", "FSR 1", "GSR 1", 0, "GSR 2"};
    return spatial_mode_valid(mode) ? names[mode] : names[SP_NATIVE];
}

// The guest pool identifier describes a storage namespace, not a single
// texture. Nonoverlapping ranges in one pool are separate allocations.
// Reject invalid or unrepresentable ranges before comparing them.
static inline int spatial_guest_disjoint(uint64_t ap,int64_t ao,int64_t an,
        uint64_t bp,int64_t bo,int64_t bn) {
    if (!ap || !bp || ao<0 || bo<0 || an<=0 || bn<=0 ||
        an>INT64_MAX-ao || bn>INT64_MAX-bo) return 0;
    return ap!=bp || ao+an<=bo || bo+bn<=ao;
}

// Scene allocations can round the two axes independently. Treat a mismatch
// of at most two source texels as the same aspect, without accepting a crop
// or an axis shrinking. Sampling proof still validates the actual grid.
static inline int spatial_guest_enlargement(uint64_t sw, uint64_t sh,
                                            uint64_t dw, uint64_t dh) {
    if (!sw || !sh || sw > dw || sh > dh || (sw == dw && sh == dh) ||
        dw > UINT32_MAX || dh > UINT32_MAX) return 0;
    uint64_t lhs = sw * dh, rhs = sh * dw;
    uint64_t delta = lhs > rhs ? lhs - rhs : rhs - lhs;
    return delta <= 2 * (dw > dh ? dw : dh);
}

// Sampler capabilities for the certified composition draw. Spatial
// Bilinear's original-program patch needs linear clamp; full-grid
// replacements use their own sampler or independently sampled snapshot.
// The original sampler remains bound for guestSmoothstep fallback.
enum { SP_GUEST_COLOR_SAMPLE=1, SP_GUEST_LINEAR_CLAMP=2 };
static inline int spatial_guest_sampler_caps(unsigned refusal) {
    // Missing sampler/registration, forced integer-nearest, compare or
    // reduction are not a normal color sample contract.
    if (refusal & (1u|2u|4u|128u|256u)) return 0;
    return SP_GUEST_COLOR_SAMPLE | (refusal ? 0 : SP_GUEST_LINEAR_CLAMP);
}
// Internal pipeline key only; never persist this value as a user setting.
enum { SP_GUEST_GRID_BILINEAR=9, SP_GUEST_STAGED_FSR=10 };
static inline int spatial_guest_replay_mode(int requested,int caps,int temporal_ready) {
    if (!(caps&SP_GUEST_COLOR_SAMPLE)) return SP_NATIVE;
    if (requested==SP_SGSR2) return temporal_ready?SP_SGSR2:SP_SGSR1;
    if (requested==SP_BILINEAR && !(caps&SP_GUEST_LINEAR_CLAMP))
        return SP_GUEST_GRID_BILINEAR;
    return requested;
}
static inline int spatial_guest_report_mode(int mode) {
    return mode==SP_GUEST_GRID_BILINEAR?SP_BILINEAR:mode==SP_GUEST_STAGED_FSR?SP_FSR1:mode;
}

// Conservative indications of replay work submitted on this real frame.
enum { SP_REPLAY_SHARPENED = 1, SP_REPLAY_TEMPORAL = 2 };
// The low two bits remain the original flags; the upper bits carry the
// submitted slider value so delayed presentation never reads a newer setting.
static inline unsigned spatial_replay_pack(unsigned sharpness, int temporal) {
    if (sharpness > 100) sharpness = 100;
    return (sharpness ? SP_REPLAY_SHARPENED : 0u) |
           (temporal ? SP_REPLAY_TEMPORAL : 0u) | (sharpness << 2);
}
static inline unsigned spatial_replay_sharpness(unsigned flags) {
    return (flags & SP_REPLAY_SHARPENED) ? flags >> 2 : 0;
}
static inline unsigned spatial_replay_bits(unsigned flags) {
    return flags & (SP_REPLAY_SHARPENED | SP_REPLAY_TEMPORAL);
}


// Legacy settings only requested sharpening through a reconstruction backend.
// Freeze that choice at load time so switching upscalers preserves the toggle.
static inline int dm_rcas_restore(int saved, int legacy_mode) {
    return saved >= 0 ? saved != 0 : spatial_mode_valid(legacy_mode) && legacy_mode != SP_NATIVE;
}

int dm_spatial_mode(void);
int dm_rcas_enabled(void);
int dm_rcas_saved_strength(void);
int dm_fsr_sharpness(void);  // effective RCAS strength for rendering
