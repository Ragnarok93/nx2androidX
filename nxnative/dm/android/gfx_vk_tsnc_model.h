// TSNC FMA model subset. See docs/TSNC.md for the Intel reference and license.
// Contiguous FP32 input, repacked from layer buffers, not an SDK file parser.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    float w0[4][12][8], b0[32];
    float w1[4][32][8], b1[32];
    float w2[32][12], b2[12]; // nine outputs, padded to three vec4s
} nx_tsnc_model;

_Static_assert(sizeof(float)==4 && sizeof(nx_tsnc_model)==1868*4, "TSNC std430 size");
_Static_assert(offsetof(nx_tsnc_model,w1)==416*4 && offsetof(nx_tsnc_model,w2)==1472*4,
               "TSNC std430 weight offsets");

// Deliberately scalar, independent of the shader's vec4 accumulation.
static inline void nx_tsnc_decode(const nx_tsnc_model *m, const float in[12], float out[9]) {
    float a[32], b[32];
    for (int i=0;i<32;i++) {
        float x=m->b0[i];
        for (int j=0;j<12;j++) x+=in[j]*m->w0[i/8][j][i%8];
        a[i]=x>0 ? x : 0;
    }
    for (int i=0;i<32;i++) {
        float x=m->b1[i];
        for (int j=0;j<32;j++) x+=a[j]*m->w1[i/8][j][i%8];
        b[i]=x>0 ? x : 0;
    }
    for (int i=0;i<9;i++) {
        float x=m->b2[i];
        for (int j=0;j<32;j++) x+=b[j]*m->w2[j][i];
        out[i]=x;
    }
}
