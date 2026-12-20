#version 450
layout(binding=0) uniform sampler2D latent[4];
layout(std430,binding=1) readonly buffer Data {
    vec4 w0[96], b0[8], w1[256], b1[8], w2[96], b2[3];
    vec4 requests[];
};
layout(push_constant) uniform Sample { uint first; };
layout(location=0) out vec4 maps[3];
#include "include/tsnc_inference.h"
#include "include/tsnc_sample.h"

void main() {
    vec4 q=requests[first+uint(gl_FragCoord.x)];
    vec3 material[3];
    tsncSampleLod(q.xy,q.z,uint(q.w),material);
    for (int i=0;i<3;i++) maps[i]=vec4(material[i],1.0);
}
