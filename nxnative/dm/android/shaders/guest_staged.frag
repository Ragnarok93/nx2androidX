#version 450
#extension GL_GOOGLE_include_directive : require
#define A_GPU 1
#define A_GLSL 1
#include "ffx_a.h"
#define FSR_EASU_F 1
#define FSR_RCAS_F 1
#include "ffx_fsr1.h"
#include "guest_filter_input.h"
#include "guest_easu_grid.h"

// Keep the independent source sampler for exact fused fallback. The second
// binding holds only a certified, same-source RGBA8 EASU intermediate.
layout(set = 2, binding = 0) uniform sampler2D gridTex;
layout(set = 2, binding = 1) uniform sampler2D stagedTex;
ivec2 stagedExtent;
bool stagedReady;
#define GUEST_STAGED_FSR 1
#include "guest_fsr_core.h"

void main() {
    vec2 uv = interpolated.xy;
    vec2 size = vec2(textureSize(tex, 0));
    if (!guestFullGrid(uv, size)) {
        color = vec4(guestSmoothstep(uv), 0.0);
        return;
    }
    stagedExtent = textureSize(stagedTex, 0);
    stagedReady = all(equal(vec2(stagedExtent), draw.targetSize));
    color = vec4(fsr(uv, size), 0.0);
}
