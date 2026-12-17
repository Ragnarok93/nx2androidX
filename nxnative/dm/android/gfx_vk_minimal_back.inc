// Android adaptation of shirai91/nx2android #577. A later CPU relocation
// needs the block-linear bytes, not just the resident Vulkan image. Keep
// each readback in the recording slot until its GPU fence has completed.
// Only store the mip actually written. Never copy untouched mips or padding.
#include "../gfx/tex/nvn_deswizzle.h"
enum { TILE_LIMIT = 512, TILE_BYTES = 16u<<20 };
typedef struct {
    nvn_texdesc d;
    uint8_t *mem, *linear;
    uint64_t offset, length, serial;
    unsigned level, pitch;
} tile_store;
typedef struct { unsigned count, bytes; tile_store items[TILE_LIMIT]; } tile_batch;
static tile_batch tile_slots[NSLOT];

static int tile_shape(const nvn_texdesc *d, unsigned lv) {
    return d->target==NVN_TEXTURE_TARGET_2D && d->format==NVN_FORMAT_RG8 &&
        (d->flags & NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT) &&
        !(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) &&
        d->width==260 && d->height==260 && d->depth==1 && d->levels==9 &&
        (d->samples==0 || d->samples==1) && !d->pkg_block_h && lv<9;
}

void vk_minimal_store(const vkimg_t *im,const tex_t *t,unsigned lv) {
    if (!t->pool || !t->mem || t->has_layout || !tile_shape(&t->d,lv) ||
        g_cur<0 || im->fmt!=VK_FORMAT_R8G8_UNORM || im->w!=260 || im->h!=260 ||
        im->levels!=9 || im->layers!=1 || im->samples>1 || im->d!=1 ||
        !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return;
    nvn_texlayout layout;
    nvn_tex_layout(&t->d,&layout);
    uint64_t off,len;
    if (!layout.size || layout.size!=t->L.size || layout.size>512u*1024 ||
        (uintptr_t)t->mem>UINTPTR_MAX-layout.size ||
        !nvn_tex_level_slice(&t->d,&layout,lv,0,&off,&len)) return;
    tile_batch *batch=&tile_slots[g_cur];
    uint32_t side=260u>>lv, size=side*side*2;
    if (batch->count>=TILE_LIMIT || size+len>TILE_BYTES-batch->bytes) return;
    // Take a before-image of this level. A CPU refill or a remapped pool
    // wins over an outstanding old readback, even at the same address.
    uint64_t addr=(uintptr_t)t->mem;
    int across=0;
    pthread_rwlock_rdlock(&g_pool_mu);
    vkpool_t *pool=pool_lookup_locked(addr,layout.size,&across);
    uint64_t serial=pool && pool->flags==0x24 && pool->zero_copy &&
        !pool->noncoherent && !pool->has_inner ? pool->serial : 0;
    pthread_rwlock_unlock(&g_pool_mu);
    if (!serial) return;
    VkBuffer buffer; VkDeviceSize pos;
    uint8_t *linear=vk_scratch_try(size+len,16,&buffer,&pos);
    if (!linear) return;
    pthread_rwlock_rdlock(&g_pool_mu);
    pool=pool_lookup_locked(addr,layout.size,&across);
    int valid=pool && pool->serial==serial && !pool->has_inner;
    if (valid) memcpy(linear+size,t->mem+off,len);
    pthread_rwlock_unlock(&g_pool_mu);
    if (!valid) return;
    VkCommandBuffer cb=vk_cmd();
    VkBufferImageCopy region={pos,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,lv,0,1},{0,0,0},{side,side,1}};
    vk_img_barrier_all(cb);
    vkCmdCopyImageToBuffer(cb,im->img,VK_IMAGE_LAYOUT_GENERAL,buffer,1,&region);
    VkMemoryBarrier host={VK_STRUCTURE_TYPE_MEMORY_BARRIER,NULL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,NULL,0,NULL);
    vk_img_barrier_all(cb);
    // Earlier transfers stay fence-owned. Only the last store to a mip is published.
    for (unsigned i=0;i<batch->count;i++) {
        tile_store *old=&batch->items[i];
        if (old->mem==t->mem && old->level==lv) old->mem=NULL;
    }
    batch->items[batch->count++]=(tile_store){t->d,t->mem,linear,off,len,serial,lv,side*2};
    batch->bytes+=(unsigned)(size+len);
    vk_gpu_wrote(addr+off,len);
}

static void tile_complete(int slot) {
    if (slot<0) return;
    tile_batch *batch=&tile_slots[slot];
    for (unsigned i=0;i<batch->count;i++) {
        const tile_store *w=&batch->items[i];
        if (!w->mem) continue;
        int across=0;
        pthread_rwlock_rdlock(&g_pool_mu);
        vkpool_t *pool=pool_lookup_locked((uintptr_t)w->mem,w->offset+w->length,&across);
        uint8_t *prev=w->linear+w->pitch*(260u>>w->level);
        if (pool && pool->serial==w->serial && !pool->has_inner &&
            !memcmp(prev,w->mem+w->offset,w->length)) {
            dm_guest_write_prepare(w->mem+w->offset,w->length);
            if (nvn_swizzle(&w->d,w->level,0,w->linear,w->pitch,w->mem))
                VKRED_ONCE(202,"minimal-layout writeback rejected mip %u",w->level);
        }
        pthread_rwlock_unlock(&g_pool_mu);
    }
}
