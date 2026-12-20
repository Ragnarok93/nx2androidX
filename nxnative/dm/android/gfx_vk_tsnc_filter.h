// Reference sampler for UV and explicit LOD queries over a complete output
// pyramid. Evaluate the network at integer texels before RGB8 conversion.
#pragma once
#include "gfx_vk_tsnc_sample.h"

typedef struct { float u,v,lod,flags; } nx_tsnc_query;
_Static_assert(sizeof(nx_tsnc_query)==16,"TSNC request stride");

static inline unsigned nx_tsnc_address(int p,int n,unsigned mode) {
    if (!mode) return p<0 ? 0 : p<n ? p : n-1;
    int period=n*(mode==2 ? 2 : 1);
    int k=p%period;
    if (k<0) k+=period;
    return k<n ? k : period-1-k;
}

static inline int nx_tsnc_filter(const nx_tsnc_bundle *b,nx_tsnc_query q,float rgb[9]) {
    if (!b || !rgb || !b->latent[0].count || !isfinite(q.lod) ||
        !(fabsf(q.u)<=16384.f && fabsf(q.v)<=16384.f && q.flags>=0 && q.flags<=511))
        return 0;
    unsigned flags=(unsigned)q.flags, u=(flags>>2)&3, v=(flags>>4)&3;
    if (q.flags!=flags || u==3 || v==3) return 0;
    int linear=flags&1;
    float lod=fminf(fmaxf(q.lod,0.f),(float)(b->latent[0].count-1));
    if (!(flags&2)) lod=ceilf(lod-0.5f);
    memset(rgb,0,9*sizeof *rgb);
    for (unsigned k=(unsigned)lod;k<=(unsigned)ceilf(lod);k++) {
        const nx_tsnc_mip *m=&b->latent[0].mip[k];
        float x=q.u*m->width-linear*0.5f, y=q.v*m->height-linear*0.5f;
        int ix=(int)floorf(x),iy=(int)floorf(y);
        float wx[2]={1,0},wy[2]={1,0};
        if (linear) {
            wx[1]=x-ix; wx[0]=1-wx[1];
            wy[1]=y-iy; wy[0]=1-wy[1];
        }
        for (int j=0;j<=linear;j++) for (int i=0;i<=linear;i++) {
            float weight=(1.f-fabsf(lod-k))*wx[i]*wy[j];
            if (!weight) continue;
            float input[12],output[9];
            if (!nx_tsnc_sample(b,k,nx_tsnc_address(ix+i,m->width,u),
                                nx_tsnc_address(iy+j,m->height,v),input)) return 0;
            nx_tsnc_decode(&b->model,input,output);
            for (unsigned c=0;c<9;c++) {
                if (!isfinite(output[c])) return 0;
                float s=floorf(fminf(1.f,fmaxf(0.f,output[c]))*255.f+0.5f)/255.f;
                if (flags&(64u<<(c/3)))
                    s=s<=0.04045f ? s/12.92f : powf((s+0.055f)/1.055f,2.4f);
                rgb[c]+=s*weight;
            }
        }
    }
    return 1;
}

// Packed as four std430 vec4s. The output and all four
// latent pyramids use their full mip ranges.
enum { NX_TSNC_LOD, NX_TSNC_GRAD, NX_TSNC_IMPLICIT, NX_TSNC_MAG_LINEAR=512 };
typedef struct {
    nx_tsnc_query q;
    float dudx,dvdx,dudy,dvdy;
    float bias,min_lod,max_lod,mode;
    float mapping[3],reserved;
} nx_tsnc_request;
_Static_assert(sizeof(nx_tsnc_request)==64,"TSNC filtered request stride");

// dUV is normalized and measured before addressing. Compute the footprint in
// output texels, never in a lower-resolution latent. Use double for the CPU
// oracle to avoid overflow or underflow in squared lengths.
static inline int nx_tsnc_resolve(const nx_tsnc_bundle *b,const nx_tsnc_request *r,nx_tsnc_query *out) {
    if (!b || !r || !out || !b->latent[0].count || !isfinite(r->bias) ||
        !isfinite(r->min_lod) || !isfinite(r->max_lod) || r->min_lod>r->max_lod ||
        !(r->q.flags>=0 && r->q.flags<=1023) || !isfinite(r->q.lod)) return 0;
    unsigned flags=(unsigned)r->q.flags;
    if (flags!=r->q.flags || (flags&12)==12 || (flags&48)==48) return 0;
    float level=r->q.lod;
    if (r->mode==NX_TSNC_GRAD || r->mode==NX_TSNC_IMPLICIT) {
        const nx_tsnc_mip *m=b->latent[0].mip;
        if (!isfinite(r->dudx) || !isfinite(r->dvdx) || !isfinite(r->dudy) || !isfinite(r->dvdy)) return 0;
        double dx=hypot((double)r->dudx*m->width,(double)r->dvdx*m->height);
        double dy=hypot((double)r->dudy*m->width,(double)r->dvdy*m->height);
        double rho=fmax(dx,dy);
        level=rho ? (float)log2(rho) : -INFINITY;
    } else if (r->mode!=NX_TSNC_LOD) return 0;
    level=fminf(r->max_lod,fmaxf(r->min_lod,level+r->bias));
    // The filter decision precedes mip rounding and clamping to the view.
    unsigned linear=level<=0 ? !!(flags&NX_TSNC_MAG_LINEAR) : flags&1;
    *out=(nx_tsnc_query){r->q.u,r->q.v,level,(float)((flags&510u)|linear)};
    return 1;
}
