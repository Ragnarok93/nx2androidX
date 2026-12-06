#version 450
#extension GL_GOOGLE_include_directive : require
#define A_GPU 1
#define A_GLSL 1
#include "ffx_a.h"
#define FSR_EASU_F 1
#define FSR_RCAS_F 1
#include "ffx_fsr1.h"
#include "gsr1_filter.h"

#include "guest_filter_input.h"
layout(constant_id = 0) const int filterMode = 2;
// Same certified image view, but with reconstruction's own linear-clamp
// sampler. The original guest sampler is reserved for native fallback.
layout(set = 2, binding = 0) uniform sampler2D gridTex;

#include "guest_fsr_core.h"

void main() {
    vec2 uv = interpolated.xy;
    vec2 size = vec2(textureSize(tex, 0));
    if (!guestFullGrid(uv, size)) {
        color = vec4(guestSmoothstep(uv), 0.0);
        return;
    }
    vec3 rgb = filterMode == 9 ? textureLod(gridTex, uv, 0.0).rgb :
        filterMode == 2 ? fsr(uv, size) : gsr1Filter(gridTex, uv, size, draw.sharpness).rgb;
    color = vec4(rgb, 0.0);
}
