// Cache binding requirements, independent of slab reservation and physical residency.
// Call only from the existing locked texture sweep, never on descriptor hits.
#pragma once
#include <stdint.h>

typedef struct {
    uint64_t by_family[7], total, cold, candidates, candidate_cold, arrays;
    uint64_t cold_arrays, candidate_arrays, cold_candidate_arrays;
    unsigned images;
} vk_bc_residency;

static inline int vk_bc_cpu_candidate(const vkimg_t *im) {
    // A complete CPU upload is a screening criterion only. A later GPU
    // write, view alias or host update must invalidate any future substitution.
    if (!im->packaged || !im->pkg_mem || !im->pkg_complete_seq ||
        im->pkg_complete_seq != im->content_seq || im->content_kind != VK_CONTENT_CPU ||
        im->pkg_upload_pending || im->pkg_sparse || im->gpu_w || im->wseq ||
        im->novl || im->plain_alias_incomplete || im->bc_of || im->bc_draw ||
        im->bc4_mask || im->rs_backing || im->present_backing || im->rs_presented ||
        im->d != 1 || im->samples != 1 || im->levels < 2 ||
        im->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_LINEAR |
                     NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE))
        return 0;
    return 1;
}

static inline void vk_bc_observe(vk_bc_residency *s, const vkimg_t *im, uint64_t now,
                                 uint64_t idle) {
    uint64_t bytes = im->native_bc_bytes;
    if (!bytes) return;
    unsigned bit = radv_bc_family_bit(im->nvn_format);
    if (!bit || bit > 64u) return;
    s->by_family[__builtin_ctz(bit)] += bytes;
    s->images++;
    s->total += bytes;
    int cold = now >= im->used && now - im->used >= idle;
    if (cold) s->cold += bytes;
    if (im->layers > 1) {
        s->arrays += bytes;
        if (cold) s->cold_arrays += bytes;
    }

    if (!vk_bc_cpu_candidate(im)) return;
    s->candidates += bytes;
    if (cold) s->candidate_cold += bytes;
    if (im->layers > 1) {
        s->candidate_arrays += bytes;
        if (cold) s->cold_candidate_arrays += bytes;
    }
}
