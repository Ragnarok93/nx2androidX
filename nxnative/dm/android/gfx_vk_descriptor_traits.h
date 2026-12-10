#pragma once

// Reflection is immutable after publication; only replay touches this cache.
// The flags classify descriptors, never cache live image/handle identities.
enum { VK_DESC_VALID=1, VK_DESC_DYNAMIC=2, VK_DESC_WRITE_UNKNOWN=4, VK_DESC_MEMO=8, VK_DESC_MEMO_CB=16, VK_DESC_CPU_READY=32, VK_DESC_TEXEL_SNAPSHOT=64, VK_DESC_ALIAS_IMAGE=128 };
// Unknown kinds and image descriptor classes remain conservative.
static inline int vk_descriptor_alias_image(int k,int d) {
    return k==RK_TEX||k==RK_TEX_C2A||k==RK_TEX_UBO||k==RK_TEXD||k==RK_IMG||k==RK_IMG_UBO||
        k>RK_SAMPD||d==RD_SAMPLED||d==RD_IMAGE||d==RD_STORAGE||d>RD_SAMPLER;
}
static inline int vk_desc_alias_memo_allowed(unsigned traits,unsigned pass_open,unsigned active,unsigned written) {
    return !(pass_open && (active&written) && (traits&VK_DESC_ALIAS_IMAGE));
}
static inline unsigned vk_descriptor_traits_get(unsigned *cache,const dmsv_bind *b,int n){
    if(*cache&VK_DESC_VALID)return *cache;
    unsigned flags=VK_DESC_VALID|VK_DESC_MEMO;
    int ncb=0;
    for(int i=0;i<n;i++){
        const int k=b[i].kind,d=b[i].desc;
        if(vk_descriptor_alias_image(k,d))flags|=VK_DESC_ALIAS_IMAGE;
        if(k==RK_TEXD||k==RK_SAMPD)flags|=VK_DESC_DYNAMIC;
        if(k==RK_TEX_UBO||k==RK_TBUF_UBO||k==RK_IMG_UBO||k==RK_SBUF_UBO||b[i].samp==RS_UBO)flags|=VK_DESC_CPU_READY;
        if(k==RK_TBUF||k==RK_TBUF_UBO)flags|=VK_DESC_TEXEL_SNAPSHOT;
        if(k==RK_SBUF||k==RK_SBUF_UBO||k==RK_IMG||k==RK_IMG_UBO||k==RK_IMG_TBUF||
           (d!=RD_UBO&&d!=RD_SAMPLED&&d!=RD_TBUF&&d!=RD_IMAGE&&d!=RD_SAMPLER))flags|=VK_DESC_WRITE_UNKNOWN;
        ncb+=k==RK_CBUF;
        if(k==RK_IMG_TBUF||k==RK_TEXD||k==RK_SAMPD||k==RK_SBUF_UBO||k==RK_UBO_PTR||
           k==RK_TEX_UBO||k==RK_IMG_UBO||k==RK_TBUF_UBO||b[i].samp==RS_UBO||i>=256)flags&=~VK_DESC_MEMO;
    }
    if(ncb>VK_DESC_MEMO_CB)flags&=~VK_DESC_MEMO;
    *cache=flags;return flags;
}
