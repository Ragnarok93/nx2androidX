#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// BOTW 1.6 handheld. Identify the vertex programs which actually sample
// the four-mip, eight-layer R16 displacement map, including depth and
// shadow draws. The fragment programs produce the first tiled lighting MRT.
static inline int vk_world_shader(int stage, uint64_t key) {
    if (stage == 1)
        return key == UINT64_C(0x3d63fd0962f02eb6) ||
               key == UINT64_C(0x1c3e5968474e37e6) ||
               key == UINT64_C(0xc7929b0aa32a66c1);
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

// shader_vk uses reduced=true. Invariant on gl_Position alone leaves
// intermediate texture coordinates and world-space reconstruction open
// to contraction and reassociation. Restore separate rounding in existing
// bundles, preserving explicit GLSL Fma, type declarations and result IDs.
static inline uint32_t *vk_world_precise(const uint32_t *w, uint32_t nw, uint32_t *out) {
    if (!w || nw < 6 || w[0] != 0x07230203 || !w[3] || w[3] > (1u<<22)) return NULL;
    uint8_t *ids = calloc(w[3], 1);
    if (!ids) return NULL;
    uint32_t insert = 0, count = 0;
    uint32_t *result = NULL;
    for (uint32_t i=5; i<nw;) {
        uint32_t op=w[i]&65535, n=w[i]>>16;
        if (!n || n>nw-i) goto done;
        if (!insert && op>=19 && op<=39) insert=i; // first OpType
        if (op==71 && n>=3 && w[i+2]==42) {
            if (w[i+1]>=w[3]) goto done;
            ids[w[i+1]]=1; // already NoContraction
        }
        // Reject decoration groups and explicit fast-math contracts.
        if (op==73 || (op==71 && n>=3 && w[i+2]==40)) goto done;
        if (op==129 || op==131 || op==133 || op==136) { // FAdd, FSub, FMul, FDiv
            if (!insert || n!=5 || !w[i+2] || w[i+2]>=w[3]) goto done;
            if (!ids[w[i+2]]) { ids[w[i+2]]=2; count++; }
        }
        i+=n;
    }
    if (!count || count>(UINT32_MAX-nw)/3) goto done;
    result=malloc(sizeof(*w)*(size_t)(nw+3*count));
    if (!result) goto done;
    memcpy(result,w,insert*sizeof(*w));
    uint32_t k=insert;
    for (uint32_t id=1;id<w[3];id++) if (ids[id]==2) {
        result[k++]=(3u<<16)|71; result[k++]=id; result[k++]=42;
    }
    memcpy(result+k,w+insert,(nw-insert)*sizeof(*w));
    *out=nw+k-insert;
done:
    free(ids);
    return result;
}
