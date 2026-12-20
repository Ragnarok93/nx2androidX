// Isotropic sampling of an RGB8 material triplet directly from four BC1
// pyramids. UV is normalized, lod is relative to the full output pyramid.
// bits 0/1: linear spatial/mip filtering. Bits 2-3 and 4-5: U and V
// (0 clamp to edge, 1 repeat, 2 mirrored repeat). Bits 6-8: sRGB maps.
int tsncAddress(int p,int size,uint mode) {
    if (mode==0u) return clamp(p,0,size-1);
    int period=mode==1u ? size : 2*size;
    int t=p<0 ? period-1-((-1-p)%period) : p%period;
    return t<size ? t : period-1-t;
}

vec3 tsncRgb(vec3 value,bool srgb) {
    vec3 q=floor(clamp(value,0.0,1.0)*255.0+0.5)/255.0;
    if (!srgb) return q;
    return mix(pow((q+0.055)/1.055,vec3(2.4)),q/12.92,lessThanEqual(q,vec3(0.04045)));
}

void tsncSampleLod(vec2 uv,float lod,uint flags,out vec3 material[3]) {
    ivec4 levels=ivec4(textureQueryLevels(latent[0]),textureQueryLevels(latent[1]),
                       textureQueryLevels(latent[2]),textureQueryLevels(latent[3]));
    float level=clamp(lod,0.0,float(levels.x-1));
    if ((flags&2u)==0u) level=ceil(level-0.5);
    bool bilinear=(flags&1u)!=0u;
    for (int i=0;i<3;i++) material[i]=vec3(0);
    // Decode each footprint texel before filtering. Interpolating latent
    // values across texels would change the nonlinear network output.
    for (int k=int(level);k<=int(ceil(level));k++) {
        float mipWeight=1.0-abs(float(k)-level);
        ivec2 size=max(textureSize(latent[0],0)>>k,ivec2(1));
        vec2 p=uv*vec2(size)-(bilinear ? 0.5 : 0.0);
        ivec2 base=ivec2(floor(p));
        vec2 f=fract(p);
        // Merge identical taps at a clamp/mirror edge or a one-texel mip.
        ivec2 a=ivec2(tsncAddress(base.x,size.x,(flags>>2)&3u),
                      tsncAddress(base.y,size.y,(flags>>4)&3u));
        ivec2 b=ivec2(tsncAddress(base.x+1,size.x,(flags>>2)&3u),
                      tsncAddress(base.y+1,size.y,(flags>>4)&3u));
        f=mix(f,vec2(0.0),equal(a,b));
        vec4 latentLod=(float(k)/float(levels.x))*vec4(levels-1);
        for (int tap=0;tap<(bilinear ? 4 : 1);tap++) {
            ivec2 delta=ivec2(tap&1,tap>>1);
            vec2 w=mix(1.0-f,f,vec2(delta));
            float weight=bilinear ? w.x*w.y*mipWeight : mipWeight;
            if (weight==0.0) continue;
            uvec2 xy=uvec2(delta.x==0 ? a.x : b.x,delta.y==0 ? a.y : b.y);
            vec3 inputs[4];
            vec4 y[3];
            tsncDecode(xy,uvec2(size),latentLod,inputs,y);
            material[0]+=weight*tsncRgb(y[0].xyz,(flags&64u)!=0u);
            material[1]+=weight*tsncRgb(vec3(y[0].w,y[1].xy),(flags&128u)!=0u);
            material[2]+=weight*tsncRgb(vec3(y[1].zw,y[2].x),(flags&256u)!=0u);
        }
    }
}

// Use unwrapped, normalized gradients. Take derivatives before any divergent
// control flow in the caller, including branches choosing a material.
float tsncGradientLod(vec2 dx,vec2 dy) {
    vec2 size=vec2(textureSize(latent[0],0));
    dx*=size;
    dy*=size;
    float rho2=max(dot(dx,dx),dot(dy,dy));
    return rho2>0.0 ? 0.5*log2(rho2) : -3.402823466e38;
}

void tsncSampleFiltered(vec2 uv,float lod,uint flags,vec3 limits,out vec3 material[3]) {
    float level=clamp(lod+limits.x,limits.y,limits.z);
    if (level<=0.0) flags=(flags&~1u)|((flags>>9)&1u);
    tsncSampleLod(uv,level,flags,material);
}

// Swizzle in linear space after filtering. A view may replicate a data
// channel into alpha, even though the model itself stores only RGB.
vec4 tsncView(vec3 rgb,uint mapping) {
    vec4 result;
    for (int c=0;c<4;c++) {
        uint src=(mapping>>(3*c))&7u;
        result[c]=src<3u ? rgb[src] : float(src==4u);
    }
    return result;
}
