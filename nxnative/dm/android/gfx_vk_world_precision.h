#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// BOTW 1.6 handheld and docked. Identify the vertex programs which actually sample
// the four-mip, eight-layer R16 displacement map, including depth and
// shadow draws. Only specialize bindings whose sampled values always
// have R001 semantics. This rewrite is per module, before descriptor
// resolution. A shared copy or reduction shader may also sample RGB at
// the same slot. Its blue channel is data, and even a zero blue would
// still lose green and alpha in the reconstructed vector.
static inline int vk_world_shader(int stage, uint64_t key) {
    if (stage == 1) {
        switch (key) {
        case UINT64_C(0x3d63fd0962f02eb6):
        case UINT64_C(0x1c3e5968474e37e6): return 3;
        case UINT64_C(0x209cb99b78b09950):
        case UINT64_C(0x34b0403373974c95): return 2;
        case UINT64_C(0xc34ca151275add16): return 1;
        default: return 0;
        }
    }
    if (stage != 0) return 0;
    switch (key) {
    case UINT64_C(0x0dc507d359513c64):
    case UINT64_C(0x26a5f1df2dea2a24):
    case UINT64_C(0x31b5af2dabba5212):
    case UINT64_C(0x361dcf04f88f12cb):
    case UINT64_C(0x3c66256a3c5f1bb5):
    case UINT64_C(0x3dbd2abb43c31f90):
    case UINT64_C(0x53b35271250fdfbd):
    case UINT64_C(0x8733ea16de0d854c):
    case UINT64_C(0xa1a1dd1123d69873):
    case UINT64_C(0xb6d712e285706530):
    case UINT64_C(0xcb0e57e000dafc83):
    case UINT64_C(0xd623b1591810eab0):
    case UINT64_C(0xdffecc924d5fe6df):
    case UINT64_C(0xe53637612d8d3c1d):
    case UINT64_C(0xee182b358e0ee48c):
    case UINT64_C(0xfcf0745d45b28b08):
        return 1;
    default: return 0;
    }
}

// The docked captures show a second filtered map on two lighting
// shaders already consuming the 96x96 map. Track the two independently.
// Other readers of the same three-layer 448x448 map include vertex
// and compute passes. Keep each guest sampler's original filtering.
static inline int vk_world_cascade(int stage, uint64_t key) {
    if (stage==0) switch (key) {
        case UINT64_C(0x11f9b0b9d493adec):
        case UINT64_C(0x26c9a746e73de72d):
        case UINT64_C(0x2f22dcdf50e336c8): return 2;
        case UINT64_C(0xfb88bf95a4b0eff6):
        case UINT64_C(0xcc1bbe084eadf014): return 3;
    }
    if (stage==1) switch (key) {
        case UINT64_C(0x7a8bb7784aec9536): return 1;
        case UINT64_C(0xf6a177ec1bcfe04a):
        case UINT64_C(0x209cb99b78b09950):
        case UINT64_C(0x34b0403373974c95): return 6;
    }
    if (stage==5 && (key==UINT64_C(0x182564512706efcd) ||
                     key==UINT64_C(0x78e80cf67d011b87))) return 4;
    return 0;
}

// Xclipse RADV 1fb017bd6f, radv_formats.c: R16_UNORM samples are nearest
// even with linear min/mag. radv_nir_lower_xclipse_filter.c covers only
// non-array 3D images. On little-endian Android a compatible RG8 view
// holds the low and high bytes. Linear/mip interpolation commutes with
// (lo + 256*hi)/257, so the existing sampler supplies addressing, mip
// selection and filtering without an extra texture or another pass.
//
// Only rewrite ordinary samples and fetches from the selected combined
// descriptor. Blue is the view tag: one on RG8, zero on the original R001
// view. This also preserves a native fallback when view creation fails.
static inline uint32_t *vk_world_r16(const uint32_t *w, uint32_t nw,
                                     unsigned binding, uint32_t *out) {
    if (!binding || !w || !out || nw<6 || w[0]!=0x07230203 || !w[3] ||
        w[3]>(1u<<21) || nw>(1u<<24)) return NULL;
    uint32_t bound=w[3], next=bound, fn=0, fp=0, v4=0, reads=0, var=0;
    uint8_t *source=calloc(bound,1);
    uint32_t *dst=NULL;
    if (!source) return NULL;
    for (uint32_t i=5;i<nw;) {
        const uint32_t *x=w+i;
        uint32_t op=x[0]&65535, n=x[0]>>16;
        if (!n || n>nw-i) goto done;
        if (op==71 && n==4 && x[2]==33 && x[3]==binding) {
            if (var || !x[1] || x[1]>=bound) goto done;
            var=x[1]; source[var]=1;
        }
        if (op==22 && n==3 && x[2]==32) fp=x[1];
        if (op==23 && n==4 && fp && x[2]==fp && x[3]==4) v4=x[1];
        if (op==54 && !fn) fn=i;
        if (fn && n>=4 && x[3]<bound && source[x[3]]) {
            // OpLoad, AccessChain, InBoundsAccessChain, CopyObject,
            // SampledImage, Image. The original sampled type stays float.
            if (op==61 || op==65 || op==66 || op==83 || op==86 || op==100) {
                if (!x[2] || x[2]>=bound) goto done;
                source[x[2]]=1;
            } else if (op>=87 && op<=98) {
                if ((op!=87 && op!=88 && op!=95) || n<5 || !v4 || x[1]!=v4 || ++reads>128)
                    goto done;
            }
        }
        i+=n;
    }
    if (!reads || !fn || !fp || !v4) goto done;
    dst=malloc(((size_t)nw+12+42*reads)*sizeof *dst);
    if (!dst) goto done;
    uint32_t k=fn, zero=next++, one=next++, weight=next++;
    memcpy(dst,w,fn*sizeof *dst);
#define WORLD_EMIT(...) do { const uint32_t ins[]={__VA_ARGS__}; \
    memcpy(dst+k,ins,sizeof ins); k+=(uint32_t)(sizeof ins/sizeof ins[0]); } while (0)
    WORLD_EMIT(4u<<16|43,fp,zero,0);
    WORLD_EMIT(4u<<16|43,fp,one,0x3f800000);
    WORLD_EMIT(4u<<16|43,fp,weight,0x3f7f00ff); // 256/257
    for (uint32_t i=fn;i<nw;) {
        const uint32_t *x=w+i;
        uint32_t op=x[0]&65535, n=x[0]>>16;
        memcpy(dst+k,x,n*sizeof *dst);
        k+=n;
        if ((op==87 || op==88 || op==95) && n>=5 && x[3]<bound && source[x[3]]) {
            if (!reads--) { free(dst); dst=NULL; goto done; }
            uint32_t raw=next++, lo=next++, hi=next++, tag=next++;
            uint32_t diff=next++, factor=next++, shift=next++, value=next++;
            dst[k-n+2]=raw;
            WORLD_EMIT(5u<<16|81,fp,lo,raw,0);
            WORLD_EMIT(5u<<16|81,fp,hi,raw,1);
            WORLD_EMIT(5u<<16|81,fp,tag,raw,2);
            WORLD_EMIT(5u<<16|131,fp,diff,hi,lo);
            WORLD_EMIT(5u<<16|133,fp,factor,tag,weight);
            WORLD_EMIT(5u<<16|133,fp,shift,diff,factor);
            WORLD_EMIT(5u<<16|129,fp,value,lo,shift);
            WORLD_EMIT(7u<<16|80,v4,x[2],value,zero,zero,one);
        }
        i+=n;
    }
#undef WORLD_EMIT
    dst[3]=next; *out=k;
done:
    free(source);
    return dst;
}
