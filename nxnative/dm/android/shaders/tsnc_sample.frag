#version 450
layout(binding=0) uniform sampler2D latent[4];
layout(std430,binding=1) readonly buffer Data {
    vec4 w0[96], b0[8], w1[256], b1[8], w2[96], b2[3];
    vec4 requests[];
};
layout(push_constant) uniform Sample { uint first,width; };
layout(location=0) out vec4 maps[3];
#include "include/tsnc_inference.h"
#include "include/tsnc_sample.h"

void main() {
    uint idx=first+4u*(uint(gl_FragCoord.y)*width+uint(gl_FragCoord.x));
    vec4 q=requests[idx],grad=requests[idx+1u],state=requests[idx+2u];
    vec2 dx=dFdxFine(q.xy),dy=dFdyFine(q.xy);
    float lod=q.z;
    if (state.w==1.0) lod=tsncGradientLod(grad.xy,grad.zw);
    if (state.w==2.0) lod=tsncGradientLod(dx,dy);
    vec3 material[3];
    tsncSampleFiltered(q.xy,lod,uint(q.w),state.xyz,material);
    uvec3 views=uvec3(requests[idx+3u].xyz);
    for (int i=0;i<3;i++) maps[i]=tsncView(material[i],views[i]);
}
