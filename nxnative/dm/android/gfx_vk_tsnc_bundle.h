// Intel TSNC v1/v2, canonical little-endian layout. See docs/TSNC.md.
// The caller owns the immutable input bytes for the lifetime of this view.
#pragma once
#include "gfx_vk_tsnc_model.h"
#include <string.h>
#include <math.h>

typedef struct {
    const uint8_t *data;
    uint32_t width, height, size;
} nx_tsnc_mip;

typedef struct {
    uint32_t count, shift_x, shift_y;
    nx_tsnc_mip mip[15];
} nx_tsnc_surface;

typedef struct {
    nx_tsnc_model model;
    nx_tsnc_surface latent[4];
    uint64_t latent_bytes;
    unsigned version, fp16;
} nx_tsnc_bundle;

static inline uint32_t nx_tsnc_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static inline uint64_t nx_tsnc_u64(const uint8_t *p) {
    return nx_tsnc_u32(p) | (uint64_t)nx_tsnc_u32(p+4)<<32;
}
static inline int nx_tsnc_scalar(const uint8_t *p, unsigned half, float *out) {
    if (!half) {
        uint32_t u=nx_tsnc_u32(p);
        if ((u&0x7f800000u)==0x7f800000u) return 0;
        memcpy(out,&u,4);
    } else {
        unsigned bits=p[0]|((unsigned)p[1]<<8), exp=(bits>>10)&31, frac=bits&1023;
        if (exp==31) return 0;
        float value=exp ? ldexpf((float)(1024+frac),(int)exp-25) : ldexpf((float)frac,-24);
        *out=(bits&32768) ? -value : value;
    }
    return 1;
}

// Check all ranges before exposing any pointers. Accept trailing per-layer
// alignment padding via explicit counts, never infer an alternative row stride.
static inline int nx_tsnc_read(const uint8_t *p, size_t n, nx_tsnc_bundle *out) {
    if (!out || !p || n<5 || memcmp(p,"TSNC",4) || (p[4]!=1 && p[4]!=2)) return 0;
    nx_tsnc_bundle b={0};
    b.version=p[4];
    size_t header=b.version==1 ? 5 : 13; // skip optional opaque SDK hash
    size_t pos=header+44;
    if (n<pos+6 || nx_tsnc_u64(p+header)!=pos || nx_tsnc_u32(p+header+8)!=4 ||
        nx_tsnc_u32(p+pos)!=3 || p[pos+4]>1 || p[pos+5]!=0) return 0;
    b.fp16=p[pos+4];
    unsigned step=b.fp16 ? 2 : 4;
    pos+=6;
    for (unsigned layer=0;layer<3;layer++) {
        unsigned inputs=layer ? 32 : 12, outputs=layer==2 ? 9 : 32;
        unsigned nw=inputs*outputs, nb=outputs;
        if (n-pos<8 || nx_tsnc_u32(p+pos)!=outputs || nx_tsnc_u32(p+pos+4)!=inputs) return 0;
        pos+=8;
        if (b.version==2) {
            if (n-pos<8) return 0;
            nw=nx_tsnc_u32(p+pos); nb=nx_tsnc_u32(p+pos+4); pos+=8;
            if (nw<inputs*outputs || nb<outputs) return 0;
        }
        if ((uint64_t)nw+nb>(n-pos)/step) return 0;
        for (unsigned j=0;j<inputs;j++) for (unsigned i=0;i<outputs;i++) {
            float *w=layer==0 ? &b.model.w0[i/8][j][i%8] :
                     layer==1 ? &b.model.w1[i/8][j][i%8] : &b.model.w2[j][i];
            if (!nx_tsnc_scalar(p+pos+(j*outputs+i)*step,b.fp16,w)) return 0;
        }
        pos+=(size_t)nw*step;
        float *bias=layer==0 ? b.model.b0 : layer==1 ? b.model.b1 : b.model.b2;
        for (unsigned i=0;i<outputs;i++)
            if (!nx_tsnc_scalar(p+pos+i*step,b.fp16,&bias[i])) return 0;
        pos+=(size_t)nb*step;
    }
    for (unsigned i=0;i<4;i++) {
        if (nx_tsnc_u64(p+header+12+i*8)!=pos || n-pos<22 || p[pos+20]!=0) return 0;
        nx_tsnc_surface *s=&b.latent[i];
        uint32_t w=nx_tsnc_u32(p+pos), h=nx_tsnc_u32(p+pos+4);
        s->count=nx_tsnc_u32(p+pos+8);
        s->shift_x=nx_tsnc_u32(p+pos+12); s->shift_y=nx_tsnc_u32(p+pos+16);
        pos+=22;
        if (!w || !h || w>16384 || h>16384 || !s->count || s->count>15) return 0;
        for (unsigned k=0;k<s->count;k++) {
            uint32_t size=((w+3)/4)*((h+3)/4)*8;
            if (size>n-pos || (w==1 && h==1 && k+1<s->count)) return 0;
            s->mip[k]=(nx_tsnc_mip){p+pos,w,h,size};
            b.latent_bytes+=size;
            pos+=size;
            w=w>1 ? w/2 : 1; h=h>1 ? h/2 : 1;
        }
    }
    if (pos!=n) return 0;
    *out=b;
    return 1;
}
