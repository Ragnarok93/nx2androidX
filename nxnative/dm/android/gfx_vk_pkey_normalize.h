#pragma once
// Included after pkey. Normalize only states ignored by the Vulkan pipeline.
// Do not change the PPE2 layout or any enabled raster, attachment or shader state.
static inline void vk_pkey_normalize(pkey *k, int independent_blend) {
    if (k->debug_mode || k->dual || k->ncol > 8) return;
    // Both demand and prewarm omit the fragment stage and its layout
    // when rasterization is discarded. Its identity and variants cannot
    // distinguish these pipelines; leave all other stages and state intact.
    if (k->raster_discard && !k->guest_filter) {
        k->key[1] = 0;
        k->um[1] = k->im[1] = k->r32[1] = 0;
        k->fdz = 0;
    }
    if (!k->dt) { k->dw = 0; k->df = 8; } // NVN ALWAYS; depth bounds remain independent
    if (!k->st) {
        memset(k->sf, 0, sizeof k->sf);
        memset(k->sfail, 0, sizeof k->sfail);
        memset(k->szfail, 0, sizeof k->szfail);
        memset(k->szpass, 0, sizeof k->szpass);
    }
    if (!k->logic_en) k->logic_op = 0;
    for (uint32_t i = 0; i < k->ncol; ++i) {
        // With independentBlend disabled all attachment blend states must match;
        // do not independently rewrite an unused slot on such a device.
        if (independent_blend && !k->cfmt[i]) {
            k->wmask[i] = 0;
            k->blend_en &= ~(1u << i);
        }
        if (!(k->blend_en & (1u << i))) memset(&k->bl[i], 0, sizeof k->bl[i]);
    }
}

// Historical/debug/dual-source keys may retain factors for a disabled
// attachment. Only enabled blending reads a secondary fragment output.
static inline int vk_pkey_secondary_blend(const pkey *k,uint32_t i) {
    if (i>=8 || i>=k->ncol || !(k->blend_en & (1u<<i))) return 0;
    const uint32_t f[4]={k->bl[i].src,k->bl[i].dst,k->bl[i].srca,k->bl[i].dsta};
    for (unsigned j=0;j<4;j++) if (f[j]>=0x10 && f[j]<=0x13) return 1;
    return 0;
}
