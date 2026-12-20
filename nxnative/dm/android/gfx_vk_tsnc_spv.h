// Screen a validated fragment module for a direct shared material sample.
// Exact SSA identity only. Arithmetic equivalence and descriptor arrays are
// outside this subset. A match alone cannot authorize shader replacement.
#pragma once
#include <stdint.h>
#include <string.h>

static inline int nx_tsnc_shared_sample(const uint32_t *w,unsigned n,unsigned set,
                                        const unsigned slots[3]) {
    if (!w || !slots || n<6 || n>131072 || w[0]!=0x07230203u || !w[3] ||
        slots[0]==slots[1] || slots[0]==slots[2] || slots[1]==slots[2]) return 0;
    uint32_t var[3]={0},sampled[3]={0},seen=0,block=0,common=0,entry=0;
    const uint32_t *first=NULL;
    // Decorations can occur in any order. Reject decoration groups and
    // ambiguous bindings rather than guessing across descriptor sets.
    for (unsigned i=5,len;i<n;i+=len) {
        const uint32_t *p=w+i;
        unsigned op=*p&65535;
        len=*p>>16;
        if (!len || len>n-i || op==73 || op==74 || op==75) return 0;
        if (op==15) {
            if (entry || len<5 || p[1]!=4 || !p[2]) return 0;
            entry=p[2];
        }
        if (op!=71 || len!=4 || p[2]!=33) continue;
        for (unsigned j=0;j<3;j++) if (p[3]==slots[j]) {
            if (var[j] || !p[1] || p[1]>=w[3]) return 0;
            var[j]=p[1];
        }
    }
    if (!entry || !var[0] || !var[1] || !var[2] || var[0]==var[1] ||
        var[0]==var[2] || var[1]==var[2]) return 0;
    unsigned sets=0,defined=0,function=0;
    for (unsigned i=5,len;i<n;i+=len) {
        const uint32_t *p=w+i;
        unsigned op=*p&65535;
        len=*p>>16;
        if (op==54) { if (len!=5) return 0; function=p[2]; block=0; }
        if (op==56) { function=0; block=0; }
        if (op==248) { if (len!=2) return 0; block=p[1]; }
        for (unsigned j=0;j<3;j++) {
            unsigned bit=1u<<j;
            if (op==71 && len==4 && p[1]==var[j] && p[2]==34) {
                if (p[3]!=set || (sets&bit)) return 0;
                sets|=bit;
            }
            if (op==59 && len>=4 && p[2]==var[j]) {
                if (p[3]!=0 || len!=4 || (defined&bit)) return 0;
                defined|=bit;
            }
            if (!function) continue;
            // Any other reference (copy, fetch, access chain, helper call,
            // query) makes the descriptor ineligible. Literal collisions
            // can conservatively reject a compatible shader.
            for (unsigned k=1;k<len;k++) {
                if (p[k]==var[j]) {
                    if (function!=entry || op!=61 || k!=3 || len!=4 || sampled[j] ||
                        !p[2] || p[2]>=w[3]) return 0;
                    sampled[j]=p[2];
                } else if (sampled[j] && p[k]==sampled[j]) {
                    if (function!=entry || !block || k!=3 || (seen&bit)) return 0;
                    // Plain implicit, explicit Lod or Grad. No offsets,
                    // bias, comparison, projection or sparse operations.
                    if (!((op==87 && len==5) ||
                          (op==88 && ((len==7 && p[5]==2) || (len==8 && p[5]==4))))) return 0;
                    if (!first) { first=p; common=block; }
                    if (block!=common || p[0]!=first[0] || p[1]!=first[1] ||
                        memcmp(p+4,first+4,(len-4)*sizeof *p)) return 0;
                    seen|=bit;
                }
            }
        }
    }
    if (sets!=7 || defined!=7 || seen!=7) return 0;
    return (*first&65535)==87 ? 1 : first[5]==2 ? 2 : 3;
}
