#pragma once
// Included after pkey. Normalize only states ignored by the Vulkan pipeline.
// Do not change the PPE2 layout or any enabled raster, attachment or shader state.
static inline void vk_pkey_normalize(pkey *k, int independent_blend) {
    if (k->debug_mode || k->dual || k->ncol > 8) return;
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
