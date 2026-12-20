// Point-sampled CPU reference for the Intel SDK mip decoder. The first
// surface defines the output pyramid. Surface shift fields are unused.
#pragma once
#include "gfx_vk_tsnc_bundle.h"

static inline void nx_tsnc_bc1(const uint8_t *block,unsigned index,unsigned rgb[3]) {
    uint32_t c=nx_tsnc_u32(block);
    unsigned a=c&65535, b=c>>16;
    unsigned mode=(nx_tsnc_u32(block+4)>>(2*index))&3;
    for (unsigned j=0;j<3;j++) {
        unsigned shift=j==0 ? 11 : j==1 ? 5 : 0;
        unsigned bits=j==1 ? 6 : 5, mask=(1u<<bits)-1;
        unsigned u=(a>>shift)&mask, v=(b>>shift)&mask;
        u=(u<<(8-bits))|(u>>(2*bits-8));
        v=(v<<(8-bits))|(v>>(2*bits-8));
        if (mode<2) rgb[j]=mode ? v : u;
        else if (a>b) rgb[j]=mode==2 ? (2*u+v)/3 : (u+2*v)/3;
        else rgb[j]=mode==2 ? (u+v)/2 : 0;
    }
}

static inline void nx_tsnc_point(const nx_tsnc_mip *m,unsigned x,unsigned y,
                                 unsigned w,unsigned h,unsigned rgb[3]) {
    // Integer pixel centres keep exact half-texel boundaries deterministic.
    unsigned px=((2*x+1)*m->width)/(2*w), py=((2*y+1)*m->height)/(2*h);
    unsigned block=(py/4)*((m->width+3)/4)+px/4;
    nx_tsnc_bc1(m->data+block*8,(py%4)*4+px%4,rgb);
}

static inline int nx_tsnc_sample(const nx_tsnc_bundle *b,unsigned level,
                                 unsigned x,unsigned y,float input[12]) {
    if (level>=b->latent[0].count) return 0;
    const nx_tsnc_mip *out=&b->latent[0].mip[level];
    if (x>=out->width || y>=out->height) return 0;
    for (unsigned i=0;i<4;i++) {
        const nx_tsnc_surface *s=&b->latent[i];
        float lod=((float)level/b->latent[0].count)*(s->count-1);
        unsigned lo=(unsigned)lod, hi=lo+1<s->count ? lo+1 : lo;
        unsigned a[3],c[3];
        nx_tsnc_point(&s->mip[lo],x,y,out->width,out->height,a);
        nx_tsnc_point(&s->mip[hi],x,y,out->width,out->height,c);
        for (unsigned j=0;j<3;j++)
            input[3*i+j]=floorf(a[j]+((float)c[j]-a[j])*(lod-lo)+0.5f)*(1.f/255.f);
    }
    return 1;
}
