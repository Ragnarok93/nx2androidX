#pragma once
#include <stdint.h>
#include <stddef.h>

// Values are encoded as 0 unknown, 1 float, 2 unsigned, 3 signed.
// Parse only global declarations, once at shader load. No heap allocation
// or per-draw reflection. Accept only an unambiguous 32-bit DimBuffer
// sampled resource in the requested descriptor set.
static inline uint32_t dm_spv_texel_numeric(const uint32_t *w,uint32_t nw,
        uint32_t binding,uint32_t set) {
    if (!w||nw<5||w[0]!=0x07230203u||!w[3]) return 0;
    uint32_t end=0,var=0;
    for(uint32_t i=5;i<nw;) {
        uint32_t n=w[i]>>16,op=w[i]&65535u;
        if(!n||n>nw-i) return 0;
        if(op==54) {if(n!=5)return 0;end=i;break;}
        if(op==71&&n==4&&w[i+2]==33&&w[i+3]==binding) {
            if(var||!w[i+1]||w[i+1]>=w[3])return 0;
            var=w[i+1];
        }
        i+=n;
    }
    if(!end||!var)return 0;
    uint32_t type=0;int set_seen=0;
    for(uint32_t i=5;i<end;) {
        uint32_t n=w[i]>>16,op=w[i]&65535u;
        if(op==71&&n==4&&w[i+1]==var&&w[i+2]==34) {
            if(set_seen||w[i+3]!=set)return 0;
            set_seen=1;
        }
        if(op==59&&n>=4&&w[i+2]==var) {
            if(type||w[i+3]!=0)return 0; // UniformConstant
            type=w[i+1];
        }
        i+=n;
    }
    if(!set_seen||!type)return 0;
    int image_seen=0,pointer_seen=0;
    for(unsigned depth=0;depth<8&&type&&type<w[3];depth++) {
        uint32_t next=0;
        for(uint32_t i=5;i<end;) {
            uint32_t n=w[i]>>16,op=w[i]&65535u;
            if(n>=2&&w[i+1]==type&&op>=19&&op<=39) {
                if(op==32&&n==4&&!pointer_seen&&depth==0&&w[i+2]==0) {
                    pointer_seen=1;next=w[i+3];
                } else if(!image_seen&&pointer_seen&&
                    ((op==27&&n==3)||(op==28&&n==4)||(op==29&&n==3))) next=w[i+2];
                else if(!image_seen&&pointer_seen&&op==25&&n>=9&&w[i+3]==5&&w[i+7]==1) {
                    image_seen=1;next=w[i+2];
                } else if(image_seen&&op==22&&n==3&&w[i+2]==32)return 1;
                else if(image_seen&&op==21&&n==4&&w[i+2]==32&&w[i+3]<=1)return w[i+3]?3:2;
                else return 0;
                break;
            }
            i+=n;
        }
        if(!next||next==type)return 0;
        type=next;
    }
    return 0;
}
