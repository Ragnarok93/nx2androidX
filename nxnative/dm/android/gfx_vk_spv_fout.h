#ifndef NX_SPV_FOUT_H
#define NX_SPV_FOUT_H
// Fragment output bit retyping, adapted from igawa6/peanuts-native
// eb40bc6bc7dee0d39e093cb05f63b41ee5393c5a, dm/gfx/vk_android/vka_spvpatch.c.
// SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
enum { OpExtInst=12, OpName=5, OpMemberName=6, OpEntryPoint=15,
       OpTypeInt=21, OpTypeFloat=22, OpTypeVector=23, OpTypePointer=32,
       OpFunction=54, OpVariable=59, OpLoad=61, OpStore=62,
       OpAccessChain=65, OpInBoundsAccessChain=66, OpDecorate=71,
       OpMemberDecorate=72, OpBitcast=124, OpDecorateId=332,
       OpDecorateString=5632, OpMemberDecorateString=5633,
       DecLocation=30, SCOutput=3 };
typedef struct { uint32_t *w; size_t n,cap; } vec_t;
static int put_n(vec_t *v,const uint32_t *x,size_t n) {
    if (n > SIZE_MAX/sizeof(uint32_t)-v->n) return 0;
    if (v->n+n > v->cap) {
        size_t cap=v->cap?v->cap:4096;
        while (cap<v->n+n) { if (cap>SIZE_MAX/sizeof(uint32_t)/2) return 0; cap*=2; }
        uint32_t *p=realloc(v->w,cap*sizeof(uint32_t)); if (!p) return 0;
        v->w=p;v->cap=cap;
    }
    for(size_t k=0;k<n;k++) v->w[v->n++]=x[k];
    return 1;
}
// Only ordinary location-decorated scalar/vector 32-bit float outputs.
static int nx_spv_float_outputs_checked(const uint32_t *w,size_t nw,uint32_t *out) {
    if (!w || nw<5 || w[0]!=0x07230203 || !w[3] || w[3]>0x400000u) return 0;
    uint32_t bound=w[3], result=0;
    unsigned char *ty=calloc(bound,1),*loc=calloc(bound,1);
    if(!ty||!loc) { free(ty);free(loc);return 0; }
    for(size_t i=5;i<nw;) {
        unsigned len=w[i]>>16,op=w[i]&0xffff;
        if(!len||len>nw-i) { free(ty);free(loc);return 0; }
        if(op==OpDecorate&&len>=4&&w[i+1]<bound&&w[i+2]==DecLocation&&w[i+3]<32) loc[w[i+1]]=w[i+3]+1;
        if(op==OpTypeFloat&&len>=3&&w[i+1]<bound&&w[i+2]==32) ty[w[i+1]]=1;
        if(op==OpTypeVector&&len>=4&&w[i+1]<bound&&w[i+2]<bound&&ty[w[i+2]]==1&&w[i+3]>=2&&w[i+3]<=4) ty[w[i+1]]=1;
        if(op==OpTypePointer&&len>=4&&w[i+1]<bound&&w[i+3]<bound&&w[i+2]==SCOutput&&ty[w[i+3]]==1) ty[w[i+1]]=2;
        if(op==OpVariable&&len>=4&&w[i+1]<bound&&w[i+2]<bound&&w[i+3]==SCOutput&&ty[w[i+1]]==2&&loc[w[i+2]]) result|=1u<<(loc[w[i+2]]-1);
        if(op==OpFunction) break;
        i+=len;
    }
    free(ty);free(loc);*out=result;return 1;
}
static inline uint32_t nx_spv_float_outputs(const uint32_t *w,size_t nw) {
    uint32_t out=0;
    (void)nx_spv_float_outputs_checked(w,nw,&out);
    return out;
}
// Immutable SPIR-V: publish only a successful classification, including zero.
// Relaxed atomics suffice because the cache word contains the entire result;
// simultaneous first requests may compute the same mask independently.
static inline int nx_spv_float_outputs_cached(uint64_t *cache,const uint32_t *w,size_t nw,uint32_t *out) {
    const uint64_t valid=UINT64_C(1)<<32;
    uint64_t value=__atomic_load_n(cache,__ATOMIC_RELAXED);
    if (value&valid) { *out=(uint32_t)value;return 1; }
    if (!nx_spv_float_outputs_checked(w,nw,out)) return 0;
    __atomic_store_n(cache,valid|*out,__ATOMIC_RELAXED);
    return 1;
}
static uint32_t *nx_spv_fout_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *loc = NULL, *ty = NULL; vec_t o = {0};   // cls[id]: 1 uint / 2 int, bit 4 the whole variable (else a component chain); ty: for each float type id its components (1..4), 0 none
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!bound || bound > 0x400000u) { snprintf(err, errn, "invalid ID bound"); return NULL; }
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no output, or an output both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(loc = calloc(bound, 4)) || !(ty = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}}, p_out_int[2][5] = {{0}};   // [uint/int][components]; the existing types
    uint32_t *ptee = calloc(bound, 4); if (!ptee) FAIL("out of memory");                // Output pointer type → its pointee
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(ptee); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && w[i + 1] < bound) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) {
            ptee[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) { if (w[i + 3] == t_int[c] && t_int[c]) p_out_int[c][1] = w[i + 1]; for (int n = 2; n <= 4; n++) if (w[i + 3] == t_ivec[c][n] && t_ivec[c][n]) p_out_int[c][n] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The output variables to retype: Location in a mask, a pointer to a float or float vector
    uint32_t moved[32], mcomp[32]; int nmoved = 0; uint32_t found = 0, need[2] = {0};   // need[c]: bit n = the integer type of n components (and its pointers) is used
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 32 && ((umask | smask) >> l & 1)) {
                if (!n) { free(ptee); FAIL("output %u is not a float or float vector", l); }
                if (len > 4) { free(ptee); FAIL("output %u has an initializer", l); }   // (the translator emits none; re-emitted without it, unwritten components would change)
                if (nmoved == 32) { free(ptee); FAIL("too many outputs"); }
                int c = umask >> l & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16; mcomp[nmoved] = n; moved[nmoved++] = id;
                found |= 1u << l; need[c] |= 1u << n | 2u;   // (the scalar for component chains)
            }
        }
        i += len;
    }
    free(ptee);
    if (found != (umask | smask)) FAIL("outputs %#x are not float Output variables", (umask | smask) & ~found);
    // New ids for the types the module lacks
    uint32_t nb = bound, mk_t[2][5] = {{0}}, mk_p[2][5] = {{0}};
    for (int c = 0; c < 2; c++) for (int n = 1; n <= 4; n++) if (need[c] >> n & 1) {
        if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
        if (!p_out_int[c][n]) p_out_int[c][n] = mk_p[c][n] = nb++;
    }
    if ((need[0] && !t_ivec[0][1]) || (need[1] && !t_ivec[1][1])) FAIL("no scalar type");
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function, as in vka_spv_vin_retype)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 1; n <= 4; n++) if (mk_p[c][n]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][n], SCOutput, t_ivec[c][n]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_out_int[(cls[moved[k]] & 3) - 1][mcomp[k]], moved[k], SCOutput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t r = w[i + 2];
            if (r >= bound) FAIL("bad id");
            if (len != 5 || !(cls[w[i + 3]] & 16)) FAIL("an access chain of %u indexes into a retyped output", len - 4);
            cls[r] = (uint32_t)(c + 1);   // a component: pointer to the integer scalar
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_out_int[c][1];
            i += len; continue;
        }
        if (op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t p = w[i + 1], c = (cls[p] & 3) - 1, n = 1;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            uint32_t tmp = nb++;
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, w[i + 2]}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 2] = tmp;
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t p = w[i + 3], c = (cls[p] & 3) - 1, n = 1, ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped output (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(loc); free(ty);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(loc); free(ty); free(o.w);
    return NULL;
#undef FAIL
}
#endif
