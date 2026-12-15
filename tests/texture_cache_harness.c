// Execute the production cache lookup, upload decisions, eviction and pool drop.
// The GPU boundary stores one representative byte; this is not a Vulkan device test.
#define _POSIX_C_SOURCE 200809L
#include "nvn_obj.h"
#include <stdatomic.h>
#include "radv_test_flags.h"
#include "nvn_hmap.h"
#include "gfx_vk_resolution_active.h"
#include "gfx_vk_resolution_preflight.h"
#include "gfx_vk_resolution_ownership.h"
#include "gfx_vk_resolution_storage_format.h"
#include "gfx_vk_resolution_view.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#define VKLOG(...) ((void)0)
#define die(...) abort()
#define DM_GAME_TEX_CPU_UNCACHED 0
#define VKRED_ONCE(...) ((void)0)
typedef int pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER 0
#define pthread_mutex_lock(p) ((void)(p))
#define pthread_mutex_unlock(p) ((void)(p))
typedef struct { int depth,stencil,vk,compressed,dec; } vkfmt_t;
typedef void *VkImageView;
#define VK_NULL_HANDLE NULL
static uint64_t g_tex_gen=1;
static unsigned retired_views;
enum { VK_FORMAT_BC1_RGBA_UNORM_BLOCK = 133 };
struct vk_rs_variant { uint32_t physical_w, physical_h; };
typedef struct vkimg {
    uint64_t pool,used,pkg_used,pkg_vgen,pkg_stamp,pkg_seen,pkg_hash;
    uint64_t pkg_retry_frame,pkg_retry_seq;int pkg_upload_pending;
    int64_t off,size; int flags,looked,packaged,pkg_sparse,pkg_released,gpu_w;
    const void *pkg_span,*pkg_mem,*lin_mem;size_t pkg_len,lin_len;
    void *img,*mem,*sub;
    struct vkimg *bc_draw; // No compressed-format stand-in in this family fixture.
    struct vkimg *bc4_mask;
    VkImageView bc4_mask_view;
    uint64_t bc4_mask_seq,bc4_mask_bytes;
    unsigned family_formats,family_closed;
    int fmt,format,content,nvn_format;
    uint64_t bc_requirement_bytes;
    struct vk_rs_variant *rs_backing, *present_backing; // never adopted in this cache-only fixture
    uint32_t w,h;
    uint64_t rs_guest_addr;
    uint8_t rs_presented;
    uint64_t content_seq,wseq,plain_alias_write;
    unsigned content_kind,plain_alias_incomplete;
    int layout,novl;
    struct vkimg *ovl[8];
    nvn_texlayout plain_alias_layout;
} vkimg_t;
enum { VK_CONTENT_GPU = 1, VK_CONTENT_CPU = 2, VK_IMAGE_LAYOUT_GENERAL = 1 };
/* Native cache family tests run with the experimental alias mode off. */
static int vk_tex_plain_alias_enabled(void) {return 0;}
static void plain_alias_record_layout(vkimg_t *im,const tex_t *t,const vkfmt_t *f) {(void)t;(void)f;assert(!im->plain_alias_layout.bpb);}
static unsigned written,uploads,created,dropped;
static int write_on_protect;
static uint64_t dirty_now=1;
static unsigned char retired[4096];
static uint64_t g_tex_frame;
static const vkfmt_t *vk_fmt(int format) {static vkfmt_t f;f=(vkfmt_t){.vk=format,.compressed=format==0x44,.dec=format==0x4d};return &f;}
static vkimg_t *img_new(const tex_t *t,const vkfmt_t *f) {(void)t;vkimg_t *im=calloc(1,sizeof *im);assert(im);im->fmt=im->format=f->vk;im->nvn_format=t->d.format;im->img=(void*)(uintptr_t)++created;assert(created<sizeof retired);return im;}
static void alias_link(vkimg_t *im) {(void)im;}
static void alias_unlink(vkimg_t *im) {(void)im;}
static void vk_lrz_forget(vkimg_t *im) {(void)im;}
static void vk_tex_view_drop_all(vkimg_t *im) {(void)im;}
static void nvn_dirty_release(const void *mem,size_t len) {(void)mem;(void)len;}
static void vk_defer_free_image(void *img,void *mem) {(void)mem;unsigned n=(unsigned)(uintptr_t)img;assert(n && n<=created && !retired[n]);retired[n]=1;dropped++;}
static void vk_defer_free_image_sub(void *img,void *sub) {(void)sub;vk_defer_free_image(img,NULL);}
static void vk_defer_free_view(VkImageView view) {assert(view==(VkImageView)(uintptr_t)1);retired_views++;}
static int vk_sub_open(void) {return 1;}
static int vk_upload_cmd(void) {return 1;}
static void vk_tex_prepare(int cb,vkimg_t *im) {(void)cb;im->content=0;}
static int lin_copy(vkimg_t *im,const tex_t *t,const vkfmt_t *f) {(void)im;(void)t;(void)f;return 0;}
static int packaged_tex(const tex_t *t) {return t->has_pkg_data || t->has_layout || (written&(1u<<(t->serial-1)));}
int nvn_ft_written(const tex_t *t) {(void)t;return 0;}
void mtl_tex_cpu_written(const tex_t *t) { written |= 1u << (t->serial - 1); }
static uint64_t nvn_dirty_now(void) {return dirty_now;}
static uint64_t pkg_hash(const uint8_t *mem,size_t size) {(void)size;return mem[0];}
static void pkg_upload(vkimg_t *im,const tex_t *t,const vkfmt_t *f) {
    (void)f;uploads++;im->packaged++;im->content=t->mem[0];im->pkg_seen=im->pkg_stamp=dirty_now;im->pkg_upload_pending=0;
    im->pkg_hash=pkg_hash(t->mem,t->L.size);im->pkg_mem=t->mem;im->pkg_span=t->mem;im->pkg_len=t->L.size;
}
static int nvn_sparse_since(const void *pool,uint64_t addr,size_t size,uint64_t gen,uint64_t stamp) {(void)pool;(void)addr;(void)size;(void)gen;(void)stamp;return 0;}
static int nvn_dirty_since_span(const void *span,const void *mem,size_t size,uint64_t stamp) {(void)span;(void)mem;(void)size;return stamp<dirty_now;}
static void nvn_dirty_protect(const void *mem,size_t size) {
    (void)size;
    if(write_on_protect){((uint8_t *)mem)[0]=0x68;dirty_now++;write_on_protect=0;}
}
/* This native-only fixture has no Vulkan scaling backend. Unexpected use fails. */
static int vk_rs_tracking(void) { return 0; }
static int vk_rs_provenance(void) { return 0; }
static void ro_drop(vkimg_t *im) { (void)im; abort(); }
static void vk_rs_variant_retire(struct vk_rs_variant *v) { (void)v; abort(); }
static int vk_rs_pass_idle(void) { abort(); }
static int rs_restore_all_locked(void) { abort(); }
static void vk_rs_note(vkimg_t *im, uint32_t flags) { (void)im; (void)flags; abort(); }
static int vk_rs_require_native(vkimg_t *im) { (void)im; abort(); }
/* RESOLUTION PROVENANCE */
/* CACHE KEYS */
/* CACHE LIFETIME */
/* MATERIAL STORAGE */
/* SAMPLED PEER */
/* LOOKUP */
static vkimg_t *vk_tex_(const tex_t *t) { return vk_tex_lookup(t, 1); }
/* DROP POOL */
static uint8_t storage[4096]={0x83};
static pool_t pool={.mem=storage};
static tex_t base_tex(int format,unsigned serial) {
    return (tex_t){.magic=MAGIC('T','E','X',0),.serial=serial,.pool=&pool,.mem=storage,.L={.size=sizeof storage},
                  .d={.width=8,.height=8,.depth=1,.levels=1,.target=NVN_TEXTURE_TARGET_2D,.format=format}};
}
static void reset(void) {
    vk_tex_drop_pool(&pool);
    for(unsigned i=0;i<g_by_serial.cap;i++)if(g_by_serial.vals[i])img_drop(g_by_serial.vals[i]);
    nvn_hm_clear(&g_by_serial,NULL);assert(!g_img_n && !g_by_key.n);written=0;g_tex_frame=0;
}
static int same(tex_t a,tex_t b) {reset();vkimg_t *x=vk_tex_(&a),*y=vk_tex_(&b);assert(x && y);return x==y;}
int main(void) {
    const int families[2][4]={{NVN_FORMAT_RGBA8,NVN_FORMAT_RGBA8_SRGB,NVN_FORMAT_RGBX8,NVN_FORMAT_RGBX8_SRGB},
                             {NVN_FORMAT_BGRA8,NVN_FORMAT_BGRA8_SRGB,NVN_FORMAT_BGRX8,NVN_FORMAT_BGRX8_SRGB}};
    for(int family=0;family<2;family++)for(int array=0;array<2;array++)for(int i=0;i<4;i++)for(int j=0;j<4;j++) {
        tex_t a=base_tex(families[family][i],1),b=base_tex(families[family][j],2);
        a.d.target=b.d.target=array?NVN_TEXTURE_TARGET_2D_ARRAY:NVN_TEXTURE_TARGET_2D;assert(same(a,b));
    }
    // Metadata peers keep main's equal-description sharing in both orders.
    for(int family=0;family<2;family++)for(int f=0;f<4;f++)for(int layout=0;layout<2;layout++)for(int order=0;order<2;order++) {
        reset();tex_t plain=base_tex(families[family][f],1),pkg=base_tex(families[family][f],2);
        pkg.has_pkg_data=!layout;pkg.has_layout=layout;
        tex_t *first=order?&plain:&pkg,*second=order?&pkg:&plain;
        vkimg_t *a=vk_tex_(first);assert(a && a->content==(order?0:0x83));
        vkimg_t *b=vk_tex_(second);assert(a==b && a->content==0x83 && g_img_n==1 && g_by_key.n==1);
        a->content=0x45;a->gpu_w=1;assert(vk_tex_(second)->content==0x45);
        b->content=0x7b;assert(vk_tex_(first)->content==0x7b);
        tex_t alternate=base_tex(families[family][(f+1)%4],3);
        assert(vk_tex_(&alternate)!=a); // metadata must not admit a new format
    }
    // All 24 orders: exact peers win even when another family image exists.
    // Cross-format sharing survives only when both plain peers met first.
    for(int family=0;family<2;family++)for(int layout=0;layout<2;layout++)
    for(int i=0;i<4;i++)for(int j=0;j<4;j++)for(int k=0;k<4;k++)for(int l=0;l<4;l++) {
        if(i==j || i==k || i==l || j==k || j==l || k==l)continue;
        reset();tex_t peers[4];vkimg_t *found[4]={0};int order[]={i,j,k,l};
        for(int n=0;n<4;n++){peers[n]=base_tex(families[family][n%2],n+1);if(n>=2){peers[n].has_pkg_data=!layout;peers[n].has_layout=layout;}}
        for(int n=0;n<4;n++) {
            int id=order[n];found[id]=vk_tex_(&peers[id]);assert(found[id]);
            for(int q=0;q<=n;q++)assert(vk_tex_(&peers[order[q]])==found[order[q]]);
        }
        assert(found[0]==found[2] && found[1]==found[3]);
        assert((found[0]==found[1])==(i<2 && j<2));
        assert(g_by_key.n==(i<2 && j<2?1:2) && g_img_n==g_by_key.n);
        found[0]->content=0x29;found[0]->gpu_w=1;assert(vk_tex_(&peers[2])->content==0x29);
        found[1]->content=0x62;found[1]->gpu_w=1;assert(vk_tex_(&peers[3])->content==0x62);
    }
    reset();tex_t a=base_tex(NVN_FORMAT_RGBA8,1),b=base_tex(NVN_FORMAT_RGBA8_SRGB,2);
    vkimg_t *image=vk_tex_(&a);written=1;assert(vk_tex_(&a)==image && image->content==0x83);
    b.d.format=a.d.format;assert(vk_tex_(&b)==image && g_img_n==1);
    // An established family cannot split when metadata peers arrive later.
    reset();b.d.format=NVN_FORMAT_RGBA8_SRGB;image=vk_tex_(&a);assert(vk_tex_(&b)==image);
    tex_t pa=a,pb=b;pa.serial=3;pb.serial=4;pa.has_pkg_data=pb.has_pkg_data=1;
    assert(vk_tex_(&pa)==image && vk_tex_(&pb)==image);
    tex_t x=base_tex(NVN_FORMAT_RGBX8,5);vkimg_t *other=vk_tex_(&x);assert(other!=image);
    x.has_layout=1;assert(vk_tex_(&x)==other && g_img_n==2 && g_by_key.n==2);
    // Every image has one owner: eviction and pool deletion each retire it once.
    unsigned before=dropped;g_tex_frame=61;evict_overlaps((uint64_t)(uintptr_t)&pool,0,sizeof storage);
    assert(g_img_n==0 && g_by_key.n==0 && dropped==before+2);
    image=vk_tex_(&pa);assert(vk_tex_(&a)==image);assert(vk_tex_(&b)!=image);
    before=dropped;vk_tex_drop_pool(&pool);assert(g_img_n==0 && g_by_key.n==0 && dropped==before+2);
    // The private BC4 sampling allocation is retired exactly once with its owner.
    reset(); image=vk_tex_(&a); assert(image);
    image->bc4_mask=img_new(&a,vk_fmt(a.d.format));
    image->bc4_mask_view=(VkImageView)(uintptr_t)1;
    image->bc4_mask_seq=7;image->bc4_mask_bytes=4096;
    atomic_store(&g_bc4_mask_bytes,4096);
    uint64_t generation=g_tex_gen;before=dropped;unsigned views=retired_views;
    vk_tex_drop_pool(&pool);
    assert(!g_img_n && !g_by_key.n && dropped==before+2 && retired_views==views+1);
    assert(!atomic_load(&g_bc4_mask_bytes) && g_tex_gen==generation+1);
    // BC1 retirement must leave the independent HUD allowance untouched.
    reset(); image=vk_tex_(&a); assert(image);
    image->fmt=VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    image->bc4_mask=img_new(&a,vk_fmt(a.d.format));
    image->bc4_mask_view=(VkImageView)(uintptr_t)1;
    image->bc4_mask_seq=8;image->bc4_mask_bytes=16000000;
    atomic_store(&g_bc1_shadow_bytes,16000000);
    views=retired_views;before=dropped;
    vk_tex_drop_pool(&pool);
    assert(!atomic_load(&g_bc1_shadow_bytes) && !atomic_load(&g_bc4_mask_bytes));
    assert(dropped==before+2 && retired_views==views+1);
    // A real differing layout remains different even with equal formats.
    b=a;b.serial=2;b.has_layout=1;b.d.pkg_block_h=2;assert(!same(a,b));a.d.pkg_block_h=2;assert(same(a,b));
    a=base_tex(NVN_FORMAT_RGBA8,1);b=base_tex(NVN_FORMAT_RGBA8_SRGB,2);
    for(int mask=1;mask<=3;mask++){a.has_pkg_data=mask&1;b.has_pkg_data=(mask>>1)&1;assert(!same(a,b));}a.has_pkg_data=b.has_pkg_data=0;
    a.d.flags=b.d.flags=NVN_TEXTURE_FLAGS_LINEAR;assert(!same(a,b));a.d.flags=b.d.flags=0;
    b.d.flags=NVN_TEXTURE_FLAGS_IMAGE;assert(!same(a,b));b.d.flags=0;
    b.d.width=16;assert(!same(a,b));b.d.width=8;
    b.d.format=NVN_FORMAT_BGRA8;assert(!same(a,b));b.d.format=NVN_FORMAT_RGBA8_SRGB;
    a.has_layout=b.has_layout=1;assert(!same(a,b));a.has_layout=b.has_layout=0;
    pool.flags=NVN_MEMORY_POOL_FLAGS_VIRTUAL;assert(!same(a,b));pool.flags=0;
    a.mem=b.mem=NULL;assert(!same(a,b));a.mem=b.mem=storage;
    a.pool=b.pool=NULL;assert(!same(a,b));a.pool=b.pool=&pool;
    a.d.samples=b.d.samples=4;assert(!same(a,b));a.d.samples=b.d.samples=0;
    a.d.target=b.d.target=NVN_TEXTURE_TARGET_3D;assert(!same(a,b));
    a.d.target=b.d.target=NVN_TEXTURE_TARGET_CUBEMAP;assert(!same(a,b));
    // An IMAGE-backed GPU producer is visible through an identical sampled wrapper.
    reset(); a=base_tex(NVN_FORMAT_RGBA8,1); b=base_tex(NVN_FORMAT_RGBA8,2);
    a.d.flags=NVN_TEXTURE_FLAGS_IMAGE;
    image=vk_tex_(&a); image->gpu_w=1; image->content=0x65;
    assert(vk_tex_(&b)==image && image->content==0x65 && g_by_key.n==1);
    b.d.format=NVN_FORMAT_RGBA8_SRGB;
    assert(vk_tex_(&b)!=image);
    // Streaming may rewrite the same BC storage and register a new object.
    // Only the old serial has a CPU-written mark. The image is still shared.
    reset(); a=base_tex(0x44,1); b=base_tex(0x44,2);
    written=1; image=vk_tex_(&a);
    assert(image->content==0x83 && vk_tex_(&b)==image);
    before=uploads;
    storage[0]=0x53; dirty_now++;
    assert(vk_tex_(&b)==image && image->content==0x53 && uploads==before+1);
    assert(vk_tex_(&b)==image && uploads==before+1);
    image->gpu_w=1; image->content=0x79; dirty_now++;
    assert(vk_tex_(&b)==image && image->content==0x79 && uploads==before+1);
    // Another CPU write to the recycled BC allocation wins over the old GPU copy.
    write_on_protect=1;dirty_now++;
    assert(vk_tex_(&b)==image && image->content==0x68 && uploads==before+2);

    // CPU BC decode still reads the guest's compressed bytes without a
    // packaged layout. The cached image also refreshes on new registrations.
    reset();a=base_tex(0x4d,1);b=base_tex(0x4d,2);
    image=vk_tex_(&a);
    assert(image->content==0x68 && image->packaged);
    storage[0]=0x73; dirty_now++;
    assert(vk_tex_(&b)==image && image->content==0x73);
    storage[0]=0x68;

    int material_enabled = atoi(getenv("DM_VK_UNCACHED_MIP_INIT"));
    pool.flags=NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED;
    reset();a=base_tex(NVN_FORMAT_R8,1);a.d.levels=4;
    image=vk_tex_(&a);
    assert(image->content==(material_enabled ? 0x68 : 0));
    b=a;b.serial=2;storage[0]=0x12;dirty_now++;
    assert(vk_tex_(&b)==image && image->content==(material_enabled ? 0x12 : 0));
    // The first texture lookup as an attachment/copy destination never
    // classifies stale bytes as a material upload.
    reset();image=vk_tex_lookup(&a,0);image->gpu_w=1;image->content=0x65;
    assert(vk_tex_(&a)==image && image->content==0x65);
    reset();a.d.flags=NVN_TEXTURE_FLAGS_IMAGE;assert(vk_tex_(&a)->content==0);
    reset();a.d.flags=NVN_TEXTURE_FLAGS_COMPRESSIBLE;assert(vk_tex_(&a)->content==0);
    reset();a.d.flags=0;a.d.levels=1;assert(vk_tex_(&a)->content==0);
    reset();a.d.levels=4;pool.flags=NVN_MEMORY_POOL_FLAGS_CPU_CACHED;
    assert(vk_tex_(&a)->content==0);
    reset();pool.flags=NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED;storage[0]=0;
    assert(vk_tex_(&a)->content==0 && !!vk_tex_(&a)->packaged==material_enabled);
    storage[0]=0x83;dirty_now++;
    assert(vk_tex_(&a)->content==(material_enabled ? 0x83 : 0));
    reset();free(g_by_key.keys);free(g_by_key.vals);free(g_by_serial.keys);free(g_by_serial.vals);
    assert(created==dropped);puts("family pairs, metadata peers, upload visibility, closure and unique retirement passed");
}
