// Replay-thread only. Full GPU snapshots already bypass the descriptor
// memo and view cache. Use that window to check *all* selected bindings
// before the ordinary surface catalog suppresses repeated descriptors.
#include "gfx_vk_tsnc_sampler.h"
#include "gfx_vk_tsnc_spv.h"
#include "radv_test_flags.h"
#include "gfx_vk_bc_residency.h"

int vk_tsnc_sampler_info(VkSampler handle,VkSamplerCreateInfo *out);
int vk_tsnc_snapshot(const tex_t *t,uint64_t hash,const void *span,uint64_t stamp,
                     VkFormat format,VkComponentMapping swizzle);

typedef struct {
    surface_binding_t row;
    VkSampler sampler;
    tex_t tex;
    const void *span;
    uint64_t hash,stamp;
    int owned;
} tsnc_input;
typedef struct {
    uint64_t shader,view[3],hash[3],serial[3],stamp[3];
    unsigned owned;
    VkSampler sampler[3];
    unsigned slot[3];
} tsnc_seen;
static struct {
    uint64_t capture;
    unsigned n,attempts,bytes;
    tsnc_input inputs[32];
    tsnc_seen seen[64];
} tsnc_live;

static void tsnc_live_start(void) {
    if (tsnc_live.capture!=g_pd_capture_id) {
        tsnc_live.capture=g_pd_capture_id;
        tsnc_live.attempts=tsnc_live.bytes=0;
        surface_binding_t marker=surface_binding(NULL,VK_NULL_HANDLE,VK_FORMAT_UNDEFINED,
            (VkImageSubresourceRange){0},-1,1,0);
        surface_write_row("tsnc-screen",&marker,-1,-1,NULL,"v1");
    }
    tsnc_live.n=0;
}

static void tsnc_live_binding(const dmsv_bind *b,const VkDescriptorImageInfo *ii,
                              const vkimg_t *im,const tex_t *t) {
    if (!im || !t || !ii->imageView || !ii->sampler || !im->native_bc_bytes ||
        im->layers!=1 || im->levels<2 || im->d!=1 || im->samples!=1) return;
    if (tsnc_live.n>=32) {tsnc_live.n=33; return;}
    tsnc_input *in=&tsnc_live.inputs[tsnc_live.n++];
    extern __thread VkComponentMapping vk_view_swizzle;
    in->row=surface_binding(im,ii->imageView,vk_view_fmt,vk_view_range,b->binding,1,S.sh[1]->key);
    if (S.pass_open==2) in->row.pass++;
    in->row.view_swizzle=vk_view_swizzle;
    in->row.view_swizzle_valid=1;
    in->sampler=ii->sampler;
    in->tex=*t;
    in->span=im->pkg_span;
    in->hash=im->pkg_hash;
    in->stamp=im->pkg_stamp;
    in->owned=b->count==1 && b->dim==1 && !(b->flags&3) && b->desc==RD_SAMPLED &&
        im->target==NVN_TEXTURE_TARGET_2D && t->d.target==NVN_TEXTURE_TARGET_2D &&
        im->w==t->d.width && im->h==t->d.height && im->levels==t->d.levels &&
        vk_bc_cpu_candidate(im) && im->pkg_complete_serial==t->serial && t->serial &&
        im->pkg_mem==t->mem && im->pkg_len==t->L.size && im->pkg_span && !im->pkg_released &&
        im->pool && im->off>=0 && im->size>0 && (uint64_t)im->size==t->L.size &&
        !im->bc_reload && !(im->usage&VK_IMAGE_USAGE_STORAGE_BIT) &&
        vk_view_fmt==im->fmt && vk_view_range.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT &&
        !vk_view_range.baseMipLevel && vk_view_range.levelCount==im->levels &&
        !vk_view_range.baseArrayLayer && vk_view_range.layerCount==1;
}

static const char *tsnc_live_check(const vkshader_t *s,tsnc_input **in,const tsnc_seen *key) {
    VkSamplerCreateInfo states[3];
    for (unsigned i=0;i<3;i++) {
        const surface_binding_t *a=&in[i]->row;
        if (!in[i]->owned) return "ownership";
        for (unsigned j=0;j<i;j++) {
            const surface_binding_t *b=&in[j]->row;
            if (a->image==b->image || (a->pool==b->pool &&
                (uint64_t)a->offset<(uint64_t)b->offset+b->size &&
                (uint64_t)b->offset<(uint64_t)a->offset+a->size)) return "alias";
        }
        if (!vk_tsnc_sampler_info(in[i]->sampler,states+i)) return "sampler";
    }
    nx_tsnc_request req={0};
    if (!nx_tsnc_sampler(states,0,&req)) return "sampler";
    int kind=nx_tsnc_shared_sample(s->spv,s->nspv,s->set,key->slot);
    if (!kind) return "shader";
    for (unsigned i=0;i<3;i++) {
        tsnc_input *m=in[i];
        if (m->tex.L.size>(8u<<20)-tsnc_live.bytes) return "budget";
        tsnc_live.bytes+=(unsigned)m->tex.L.size;
        if (!vk_tsnc_snapshot(&m->tex,m->hash,m->span,m->stamp,
                              m->row.view_format,m->row.view_swizzle)) return "content";
    }
    return kind==1 ? "shared-implicit" : kind==2 ? "shared-lod" : "shared-grad";
}

static void tsnc_live_finish(const vkshader_t *s) {
    unsigned n=tsnc_live.n;
    if (n<3 || n>32 || tsnc_live.attempts>=64 || s->world_r16 || g_var_now) return;
    for (unsigned i=0;i<n && tsnc_live.attempts<64;i++) {
        tsnc_input *in[3];
        unsigned count=0;
        const surface_binding_t *a=&tsnc_live.inputs[i].row;
        for (unsigned j=0;j<n;j++) {
            tsnc_input *m=&tsnc_live.inputs[j];
            if (m->row.w!=a->w || m->row.h!=a->h || m->row.mips!=a->mips) continue;
            if (j<i) {count=0; break;}
            if (count<3) in[count]=m;
            count++;
        }
        if (count!=3) continue;
        tsnc_seen key;
        memset(&key,0,sizeof key);
        key.shader=s->key;
        for (unsigned j=0;j<3;j++) {
            key.slot[j]=in[j]->row.slot;
            key.view[j]=in[j]->row.view;
            key.hash[j]=in[j]->hash;
            key.serial[j]=in[j]->tex.serial;
            key.stamp[j]=in[j]->stamp;
            key.owned|=(unsigned)in[j]->owned<<j;
            key.sampler[j]=in[j]->sampler;
        }
        unsigned k=0;
        while (k<tsnc_live.attempts && memcmp(&key,&tsnc_live.seen[k],sizeof key)) k++;
        if (k<tsnc_live.attempts) continue;
        tsnc_live.seen[tsnc_live.attempts++]=key;
        const char *reason=tsnc_live_check(s,in,&key);
        for (unsigned j=0;j<3;j++)
            surface_write_row("tsnc-binding",&in[j]->row,-1,-1,NULL,reason);
    }
}
