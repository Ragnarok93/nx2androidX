#pragma once
#include <stdint.h>
#include <stdlib.h>

// Android counterpart to gfx/tools/cb_extent.py. Work on the actual
// Vulkan module. Only certify a Block { vec4 data[N]; } with direct,
// provably bounded reads. A missing proof leaves the guest range intact.
typedef struct {
    uint32_t def, binding, stride, high, end;
    uint8_t block, offset_zero, candidate, unsafe;
} vk_cb_id;

static inline int vk_cb_constant(const uint32_t *w,const vk_cb_id *ids,
                                 uint32_t bound,uint32_t id,uint32_t *value) {
    if (!id || id>=bound || !ids[id].def) return 0;
    const uint32_t *c=w+ids[id].def;
    if (c[0]!=((4u<<16)|43) || !c[1] || c[1]>=bound || !ids[c[1]].def) return 0;
    const uint32_t *t=w+ids[c[1]].def;
    if (t[0]!=((4u<<16)|21) || t[2]!=32) return 0;
    *value=c[3];
    return 1;
}

// A bounded index is an unsigned upper bound, never a presumed constant.
// Store max+1 so calloc, unsupported operations, forward edges and cycles
// all mean "unknown". Evaluate scalar SSA definitions once, in module order.
// Unlike rewriting the shader, this only affects the size of its CPU copy.
static inline uint32_t vk_cb_max(const vk_cb_id *ids,uint32_t bound,uint32_t id) {
    return id && id<bound ? ids[id].end-1u : UINT32_MAX;
}
static inline void vk_cb_record(const uint32_t *w,vk_cb_id *ids,uint32_t bound,
                                const uint32_t *x,uint32_t n,uint32_t op) {
    if (n<4 || !x[2] || x[2]>=bound || !x[1] || x[1]>=bound || !ids[x[1]].def) return;
    const uint32_t *type=w+ids[x[1]].def;
    if (type[0]!=((4u<<16)|21) || type[2]!=32) return;
    uint32_t a=vk_cb_max(ids,bound,x[3]), b=n>=5?vk_cb_max(ids,bound,x[4]):UINT32_MAX;
    uint32_t m=UINT32_MAX,c;
    switch (op) {
    case 43: if (n==4) m=x[3]; break; // Constant
    case 83: case 124: if (n==4) m=a; break; // CopyObject, bit-preserving Bitcast
    case 128: if (n==5 && a<=UINT32_MAX-b) m=a+b; break;
    case 132: if (n==5 && b && a<=UINT32_MAX/b) m=a*b; break;
    case 134: // UDiv
    case 137: // UMod
        if (n==5 && vk_cb_constant(w,ids,bound,x[4],&c) && c)
            m=op==134?a/c:c-1;
        break;
    case 169: // Select: both arms must be bounded
        if (n==6) { c=vk_cb_max(ids,bound,x[5]); m=b>c?b:c; }
        break;
    case 194: case 196: // ShiftRightLogical / ShiftLeftLogical
        if (n==5 && vk_cb_constant(w,ids,bound,x[4],&c) && c<32) {
            if (op==194) m=a>>c;
            else if (a<=(UINT32_MAX>>c)) m=a<<c;
        }
        break;
    case 199: if (n==5) m=a<b?a:b; break; // BitwiseAnd
    case 203: // BitFieldUExtract
        if (n==6 && vk_cb_constant(w,ids,bound,x[5],&c) && c<32) m=(1u<<c)-1u;
        break;
    case 245: // Phi: reject any as-yet unseen loop back edge
        if (n<5 || !(n&1)) break;
        m=0;
        for (uint32_t j=3;j<n;j+=2) {
            c=vk_cb_max(ids,bound,x[j]); if (c>m) m=c;
        }
        break;
    default: return;
    }
    ids[x[2]].end=m+1u;
}

static inline void vk_cb_extents(const uint32_t *w,uint32_t nw,
                                 const dmsv_bind *b,int count,uint16_t *out) {
    if (!w || nw<5 || w[0]!=0x07230203 || !w[3] || w[3]>(1u<<18) ||
        count<=0 || count>96) return;
    uint32_t bound=w[3],fn=0;
    vk_cb_id *ids=calloc(bound,sizeof *ids);
    if (!ids) return;
    for (uint32_t i=5;i<nw;) {
        const uint32_t *x=w+i;
        uint32_t n=x[0]>>16,op=x[0]&65535;
        if (!n || n>nw-i) goto done;
        if (op==54 && !fn) fn=i;
        // No pointer arithmetic, variable pointers, or decoration groups.
        if (op==67 || op==70 || (op>=73 && op<=75) ||
            (op==17 && n>=2 && (x[1]==4441 || x[1]==4442))) goto done;
        if (op==71 && n>=3 && x[1]<bound) {
            if (x[2]==2 && n==3) ids[x[1]].block=1;
            if (x[2]==6 && n==4) ids[x[1]].stride=x[3];
            if (x[2]==33 && n==4 && x[3]<=65535) ids[x[1]].binding=x[3]+1;
        }
        if (op==72 && n==5 && x[1]<bound && !x[2] && x[3]==35 && !x[4])
            ids[x[1]].offset_zero=1;
        if (!fn && (op==21 || op==22 || op==23 || op==28 || op==30 || op==32)) {
            if (n<2 || x[1]>=bound) goto done;
            ids[x[1]].def=i;
        }
        if (!fn && op==43 && n==4 && x[2]<bound) ids[x[2]].def=i;
        if (!fn && op==59 && n==4 && x[3]==2 && x[2]<bound && ids[x[2]].binding) {
            // Traverse only complete type declarations. Only one member
            // and a 16-byte stride, regardless of vector signedness.
            if (x[1]>=bound || !ids[x[1]].def) goto done;
            const uint32_t *ptr=w+ids[x[1]].def;
            if (ptr[0]==((4u<<16)|32) && ptr[2]==2 && ptr[3]<bound &&
                ids[ptr[3]].block && ids[ptr[3]].offset_zero) {
                const uint32_t *st=w+ids[ptr[3]].def;
                if (st[0]==((3u<<16)|30) && st[2]<bound && ids[st[2]].stride==16) {
                    const uint32_t *arr=w+ids[st[2]].def;
                    if (arr[0]==((4u<<16)|28) && arr[2]<bound) {
                        const uint32_t *vec=w+ids[arr[2]].def;
                        if (vec[0]==((4u<<16)|23) && vec[3]==4 && vec[2]<bound) {
                            const uint32_t *t=w+ids[vec[2]].def;
                            if ((t[0]==((3u<<16)|22) || t[0]==((4u<<16)|21)) && t[2]==32)
                                ids[x[2]].candidate=1;
                        }
                    }
                }
            }
        }
        if (fn || op==43) vk_cb_record(w,ids,bound,x,n,op);
        if (fn) {
            // Unknown uses (whole block loads, pointer arguments, copies)
            // invalidate only that binding. Literal collisions fail closed.
            for (uint32_t j=1;j<n;j++) {
                if (x[j]>=bound || !ids[x[j]].candidate) continue;
                vk_cb_id *v=&ids[x[j]];
                uint32_t member,index,lane;
                if (j!=3 || (op!=65 && op!=66) || (n!=6 && n!=7) ||
                    !vk_cb_constant(w,ids,bound,x[4],&member) || member ||
                    (index=vk_cb_max(ids,bound,x[5]))>=4095 ||
                    (n==7 && (!vk_cb_constant(w,ids,bound,x[6],&lane) || lane>=4))) {
                    v->unsafe=1;
                } else if ((index+1)*16>v->high) v->high=(index+1)*16;
            }
        }
        i+=n;
    }
    for (uint32_t id=1;id<bound;id++) {
        const vk_cb_id *v=&ids[id];
        if (!v->candidate || !v->high || v->unsafe) continue;
        for (int i=0;i<count;i++) {
            if (b[i].kind!=RK_CBUF || b[i].desc!=RD_UBO || b[i].count!=1 ||
                v->binding!=(unsigned)b[i].binding+1) continue;
            // Reject ambiguous aliases of one descriptor.
            unsigned matches=0;
            for (uint32_t j=1;j<bound;j++) matches+=ids[j].binding==v->binding;
            if (matches==1) out[i]=(uint16_t)v->high;
        }
    }
done:
    free(ids);
}
