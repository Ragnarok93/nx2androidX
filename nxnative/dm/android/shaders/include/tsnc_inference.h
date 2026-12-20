// Shared by the tile decoder and direct fragment sampler. See docs/TSNC.md.
// The caller declares the four latent views and packed model bindings.
vec3 samplePoint(sampler2D surface, uvec2 p, uvec2 extent, int mip) {
    // Adjacent fragments may select different mips, including NPOT tails.
    uvec2 dims=max(uvec2(textureSize(surface,0))>>mip,uvec2(1));
    uvec2 xy=((2u*p+1u)*dims)/(2u*extent);
    return texelFetch(surface,ivec2(xy),mip).rgb;
}

vec3 sampleLatent(sampler2D surface, uvec2 p, uvec2 extent, float level) {
    int lo=int(level);
    vec3 a=samplePoint(surface,p,extent,lo);
    vec3 b=fract(level)==0.0 ? a : samplePoint(surface,p,extent,lo+1);
    return floor(mix(a,b,fract(level))*255.0+0.5)*(1.0/255.0);
}

void tsncDecode(uvec2 p,uvec2 extent,vec4 lod,out vec3 x[4],out vec4 result[3]) {
    x=vec3[4](sampleLatent(latent[0],p,extent,lod.x),
                      sampleLatent(latent[1],p,extent,lod.y),
                      sampleLatent(latent[2],p,extent,lod.z),
                      sampleLatent(latent[3],p,extent,lod.w));
    vec4 a[8], b[8];
    for (int t=0;t<8;t+=2) {
        vec4 lo=b0[t], hi=b0[t+1];
        for (int j=0;j<12;j++) {
            float v=x[j/3][j%3];
            lo+=v*w0[t*12+2*j];
            hi+=v*w0[t*12+2*j+1];
        }
        a[t]=max(lo,0.0);
        a[t+1]=max(hi,0.0);
    }
    for (int t=0;t<8;t+=2) {
        vec4 lo=b1[t], hi=b1[t+1];
        for (int j=0;j<32;j++) {
            float v=a[j/4][j%4];
            lo+=v*w1[t*32+2*j];
            hi+=v*w1[t*32+2*j+1];
        }
        b[t]=max(lo,0.0);
        b[t+1]=max(hi,0.0);
    }
    for (int i=0;i<3;i++) {
        vec4 y=b2[i];
        for (int j=0;j<32;j++) y+=b[j/4][j%4]*w2[j*3+i];
        result[i]=i==2 ? vec4(y.x,0,0,0) : y;
    }
}
