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
        vec4 latentLod=(float(k)/float(levels.x))*vec4(levels-1);
        for (int tap=0;tap<(bilinear ? 4 : 1);tap++) {
            ivec2 delta=ivec2(tap&1,tap>>1);
            vec2 w=mix(1.0-f,f,vec2(delta));
            float weight=bilinear ? w.x*w.y*mipWeight : mipWeight;
            if (weight==0.0) continue;
            uvec2 xy=uvec2(tsncAddress(base.x+delta.x,size.x,(flags>>2)&3u),
                           tsncAddress(base.y+delta.y,size.y,(flags>>4)&3u));
            vec3 inputs[4];
            vec4 y[3];
            tsncDecode(xy,uvec2(size),latentLod,inputs,y);
            material[0]+=weight*tsncRgb(y[0].xyz,(flags&64u)!=0u);
            material[1]+=weight*tsncRgb(vec3(y[0].w,y[1].xy),(flags&128u)!=0u);
            material[2]+=weight*tsncRgb(vec3(y[1].zw,y[2].x),(flags&256u)!=0u);
        }
    }
}
