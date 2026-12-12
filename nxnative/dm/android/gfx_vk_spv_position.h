#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Pipeline key bit zero is the guest depth convention. The other bits
// carry four XOR-relative NVN viewport selectors in XYZW order. Pure Y
// inversion remains dynamic, so existing identity keys are unchanged.
static inline uint32_t dm_position_key(const uint8_t sw[4],int negative_one) {
    uint32_t map=sw[0]|(sw[1]<<3)|(sw[2]<<6)|(sw[3]<<9);
    return ((map==8?0:map)<<1)|!!negative_one;
}

// Transform the final Position output just before vertex return or geometry
// emission. Keep all intermediate reads in guest space. Supports both a
// standalone BuiltIn and the Position member of an output interface block.
static inline uint32_t *dm_spv_position(const uint32_t *w,uint32_t n,
        uint32_t key,uint32_t *out_n) {
    if (!w || n<5 || w[0]!=0x07230203 || !w[3] || w[3]>0x3fffff ||
        !key || key>0x1fff) return NULL;
    uint32_t entry=0,model=0,first=0,fn=0,sites=0,index_type=0;
    uint32_t var=0,member=UINT32_MAX,vec=0,scalar=0,pointer=0;
    uint32_t limit=w[3],next=limit;
    uint32_t *defs=calloc(limit,sizeof *defs);
    uint32_t *out=NULL;
    if (!defs) return NULL;
    for (uint32_t i=5;i<n;) {
        uint32_t len=w[i]>>16,op=w[i]&65535;
        if (!len || len>n-i) goto done;
        if (op==15) { // OpEntryPoint
            if (len<4 || entry || (w[i+1]!=0 && w[i+1]!=3)) goto done;
            model=w[i+1];entry=w[i+2];
        } else if (op==54) {
            if (len<5) goto done;
            if (!first) first=i;
            fn=w[i+2];
        } else if (op==56) fn=0;
        else if ((model==0 && op==253 && fn==entry) || (model==3 && op==218)) ++sites;
        else if (op==220) goto done; // multiple geometry streams
        else if (op==21 || op==22 || op==23 || op==30 || op==32) {
            if (len<2 || w[i+1]>=limit) goto done;
            defs[w[i+1]]=i;
            if (op==21 && len==4 && w[i+2]==32) index_type=w[i+1];
        } else if (op==71 && len==4 && w[i+2]==11 && w[i+3]==0) {
            if (w[i+1]>=limit) goto done;
            defs[w[i+1]]=i; // OpDecorate BuiltIn Position
        }
        i+=len;
    }
    if (!first || !entry || !sites) goto done;
    for (uint32_t i=5;i<first;i+=w[i]>>16) {
        if ((w[i]&65535)!=59 || w[i]>>16<4 || w[i+3]!=3) continue;
        if (w[i+1]>=limit || w[i+2]>=limit) goto done;
        uint32_t p=defs[w[i+1]],v=w[i+2];
        if (!p || w[p]!=(4u<<16|32u)) goto done;
        uint32_t type=w[p+3];
        if (type>=limit) goto done;
        if (defs[v]) {
            if (var) goto done;
            var=v;vec=type;
        } else if (defs[type] && (w[defs[type]]&65535)==30) {
            uint32_t st=defs[type];
            for (uint32_t j=5;j<first;j+=w[j]>>16) {
                if (w[j]!=(5u<<16|72u) || w[j+1]!=type || w[j+3]!=11 || w[j+4]!=0) continue;
                if (var || w[j+2]>=(w[st]>>16)-2) goto done;
                var=v;member=w[j+2];vec=w[st+2+member];
            }
        }
    }
    if (!var || !vec || vec>=limit) goto done;
    uint32_t t=defs[vec];
    if (!t || w[t]!=(4u<<16|23u) || w[t+3]!=4) goto done;
    scalar=w[t+2];
    if (scalar>=limit || !defs[scalar] || w[defs[scalar]]!=(3u<<16|22u) ||
        w[defs[scalar]+2]!=32) goto done;
    if (member!=UINT32_MAX) {
        for (uint32_t i=5;i<first;i+=w[i]>>16)
            if (w[i]==(4u<<16|32u) && w[i+2]==3 && w[i+3]==vec) pointer=w[i+1];
    }
    // Per site at most 70 words and 15 fresh IDs. Bound expansion before allocation.
    uint64_t cap=(uint64_t)n+16+72ull*sites;
    if (cap>UINT32_MAX || cap>SIZE_MAX/4 || next+16ull*sites+4>0x3fffff) goto done;
    out=malloc((size_t)cap*4);
    if (!out) goto done;
    memcpy(out,w,first*4ull);
    uint32_t at=first,idx=0,half=0;
#define POS_EMIT(op,...) do { const uint32_t a_[]={__VA_ARGS__}; \
    out[at++]=(uint32_t)((1+sizeof a_/4)<<16)|(op); \
    memcpy(out+at,a_,sizeof a_);at+=(uint32_t)(sizeof a_/4); } while(0)
    if (member!=UINT32_MAX) {
        if (!pointer) { pointer=next++; POS_EMIT(32,pointer,3,vec); }
        if (!index_type) { index_type=next++; POS_EMIT(21,index_type,32,0); }
        idx=next++; POS_EMIT(43,index_type,idx,member);
    }
    if (key&1) { half=next++; POS_EMIT(43,scalar,half,0x3f000000); }
    fn=0;
    for (uint32_t i=first;i<n;) {
        uint32_t len=w[i]>>16,op=w[i]&65535;
        if (op==54) fn=w[i+2];
        if (op==56) fn=0;
        if ((model==0 && op==253 && fn==entry) || (model==3 && op==218)) {
            uint32_t addr=var,orig=next++,c[4];
            if (idx) { addr=next++; POS_EMIT(65,pointer,addr,var,idx); }
            POS_EMIT(61,vec,orig,addr);
            for (unsigned j=0;j<4;j++) {
                unsigned sel=((key>>(1+3*j))&7)^(2*j);
                c[j]=next++; POS_EMIT(81,scalar,c[j],orig,sel>>1);
                if (sel&1) { uint32_t neg=next++; POS_EMIT(127,scalar,neg,c[j]); c[j]=neg; }
            }
            if (half) {
                uint32_t z=next++,h=next++;
                POS_EMIT(133,scalar,z,c[2],half);
                POS_EMIT(133,scalar,h,c[3],half);
                c[2]=next++; POS_EMIT(129,scalar,c[2],z,h);
            }
            uint32_t result=next++;
            POS_EMIT(80,vec,result,c[0],c[1],c[2],c[3]);
            POS_EMIT(62,addr,result);
        }
        memcpy(out+at,w+i,len*4ull);at+=len;i+=len;
    }
#undef POS_EMIT
    out[3]=next;
    *out_n=at;
done:
    free(defs);
    return out;
}
