#ifndef GFX_VK_NATIVE_PRESENT_H
#define GFX_VK_NATIVE_PRESENT_H

// Present-owner helpers. The caller already owns the adopted native lease.
// Never copy guest pointers, cached views or mutable replay provenance.
static inline vkimg_t vk_native_present_snapshot(const vkimg_t *im, vk_rs_variant *v) {
    return (vkimg_t){.img=v->image,.fmt=v->format,.aspect=v->aspect,.layout=v->layout,
        .w=v->logical_w,.h=v->logical_h,.d=im->d,.layers=im->layers,
        .levels=im->levels,.samples=im->samples,.usage=im->usage,.vtype=im->vtype,.present_backing=v};
}
static inline void vk_native_present_retain(vk_rs_variant *v) {
    if (v) atomic_fetch_add(&v->refs,1);
}
// Eight presentation slots and three FG slots; reconstruction uses its
// separate existing physical-source fence ring. A fence cannot be reused
// until its exact previous submission has been observed complete.
enum { VK_NATIVE_PRESENT_CONSUMERS = 11 };
typedef struct {
    struct { VkFence fence; vk_rs_variant *backing; } slots[VK_NATIVE_PRESENT_CONSUMERS];
} vk_native_present_consumers;
static inline int vk_native_present_submit(vk_native_present_consumers *p,VkFence fence,vk_rs_variant *v) {
    if (!v) return 1;
    if (!fence) return 0;
    unsigned vacant=VK_NATIVE_PRESENT_CONSUMERS;
    for (unsigned i=0;i<VK_NATIVE_PRESENT_CONSUMERS;i++) {
        if (p->slots[i].fence==fence) return 0;
        if (!p->slots[i].fence && vacant==VK_NATIVE_PRESENT_CONSUMERS) vacant=i;
    }
    if (vacant==VK_NATIVE_PRESENT_CONSUMERS) return 0;
    vk_native_present_retain(v);
    p->slots[vacant].fence=fence;
    p->slots[vacant].backing=v;
    return 1;
}
static inline void vk_native_present_retire(vk_native_present_consumers *p,VkFence fence) {
    if (!fence) return;
    for (unsigned i=0;i<VK_NATIVE_PRESENT_CONSUMERS;i++) if (p->slots[i].fence==fence) {
        vk_rs_variant *v=p->slots[i].backing;
        p->slots[i].fence=0;
        p->slots[i].backing=NULL;
        vk_rs_variant_destroy(v);
        return;
    }
}
#endif
