"""Only certified whole-storage uncompressed aliases receive bitwise copies."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PlainAlias(unittest.TestCase):
    def test_full_writer_copy_and_rejections(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        start = src.index('static int plain_alias_stale(')
        end = src.index('\n}', src.index('static void plain_alias_copy_locked(',start))+2
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <stddef.h>
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_LAYOUT_GENERAL 1
#define VK_IMAGE_VIEW_TYPE_2D 1
#define VK_IMAGE_USAGE_TRANSFER_SRC_BIT 1
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT 2
#define VK_CONTENT_GPU 1
#define VKLOG(...) ((void)0)
typedef int VkCommandBuffer;
typedef struct {unsigned aspectMask,mipLevel,baseArrayLayer,layerCount;} VkImageSubresourceLayers;
typedef struct {int x,y,z;} VkOffset3D;
typedef struct {unsigned width,height,depth;} VkExtent3D;
typedef struct {VkImageSubresourceLayers srcSubresource;VkOffset3D srcOffset;VkImageSubresourceLayers dstSubresource;VkOffset3D dstOffset;VkExtent3D extent;} VkImageCopy;
typedef struct {uint64_t size,layer_size;uint32_t align,layers,bpb;unsigned tileH,tileD;} nvn_texlayout;
typedef struct vkimg {uint64_t pool;int64_t off,size;unsigned img,aspect,levels,layers,d,samples,w,h,vtype,usage,layout,flags;
    int gpu_w,packaged;void *lin_mem,*rs_backing,*bc_of,*bc_draw;
    struct vkimg *ovl[8];int novl;unsigned plain_alias_incomplete;
    nvn_texlayout plain_alias_layout;
    uint64_t wseq,content_seq,plain_alias_copy_seq,guest_clear_write,plain_alias_write,last_use;unsigned content_kind;} vkimg_t;
static unsigned copies,barriers;
static void vk_img_barrier_all(int cb){(void)cb;barriers++;}
static void vkCmdCopyImage(int cb,unsigned a,int al,unsigned b,int bl,unsigned n,const VkImageCopy *r){
    (void)cb;assert(a!=b && al==1 && bl==1 && n==1);assert(r->extent.width==32 && r->extent.height==16 && r->extent.depth==1);copies++;
}
static uint64_t mtl_last_fence(void){return 99;}
'''
        # Equal-size copies should never invoke the staging path.
        if 'static int plain_alias_bpb(' in src:
            f = src.index('static int plain_alias_bpb(unsigned bpb) {')
            fixture += src[f:src.index('\n}',f)+2] + r'''
static int plain_alias_stage_copy(VkCommandBuffer cb,const vkimg_t *a,const vkimg_t *b){
    (void)cb;(void)a;(void)b;assert(0);return 0;
}
'''
        reference = r'''
static unsigned old_geometry,new_geometry;
static int reference_alias_stale(const vkimg_t *src, const vkimg_t *dst) {
    if (!src || !dst || src == dst || !src->img || !dst->img || src->img == dst->img ||
        !src->pool || src->pool != dst->pool || src->off != dst->off || src->size <= 0 || src->size != dst->size ||
        src->novl < 1 || src->novl > 8 || dst->novl < 1 || dst->novl > 8 ||
        src->plain_alias_incomplete || dst->plain_alias_incomplete ||
        src->packaged || dst->packaged || src->lin_mem || dst->lin_mem ||
        src->rs_backing || dst->rs_backing || src->bc_of || dst->bc_of || src->bc_draw || dst->bc_draw ||
        src->aspect != VK_IMAGE_ASPECT_COLOR_BIT || dst->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
        src->levels != 1 || dst->levels != 1 || src->layers != 1 || dst->layers != 1 ||
        src->d != 1 || dst->d != 1 || src->samples != 1 || dst->samples != 1 ||
        src->vtype != VK_IMAGE_VIEW_TYPE_2D || dst->vtype != VK_IMAGE_VIEW_TYPE_2D ||
        src->h != dst->h || !src->w || !dst->w || !src->h ||
        !(src->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || !(dst->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        src->layout != VK_IMAGE_LAYOUT_GENERAL || dst->layout != VK_IMAGE_LAYOUT_GENERAL) return 0;
    ++old_geometry;
    const nvn_texlayout *a = &src->plain_alias_layout, *b = &dst->plain_alias_layout;
    if (!plain_alias_bpb(a->bpb) || !plain_alias_bpb(b->bpb) || a->layers != 1 || b->layers != 1 ||
        a->size != (uint64_t)src->size || b->size != a->size ||
        a->layer_size != b->layer_size || a->align != b->align || a->tileH != b->tileH || a->tileD != b->tileD) return 0;
    uint64_t row = (uint64_t)src->w * a->bpb;
    if (row != (uint64_t)dst->w * b->bpb || row > a->size / src->h) return 0;
    // A complete writer must be newer than every potentially overlapping
    // writer, even a peer which cannot itself supply a compatible copy.
    int forward = 0, reverse = 0;
    for (int i = 0; i < src->novl; ++i) {
        const vkimg_t *p = src->ovl[i];
        if (!p || p->plain_alias_incomplete || p->wseq > src->wseq || p->content_seq > src->content_seq) return 0;
        forward |= p == dst;
    }
    for (int i = 0; i < dst->novl; ++i) {
        const vkimg_t *p = dst->ovl[i];
        if (!p || p->plain_alias_incomplete || p->wseq > src->wseq || p->content_seq > src->content_seq) return 0;
        reverse |= p == src;
    }
    if (!forward || !reverse) return 0;
    // A newer complete writer can supersede previously certified contents,
    // but not an independent, uncertified destination write.
    return src->gpu_w && src->plain_alias_write && src->plain_alias_write == src->wseq &&
        src->content_kind == VK_CONTENT_GPU && src->content_seq > dst->content_seq && src->wseq >= dst->wseq &&
        ((!dst->gpu_w && !dst->content_seq) ||
         (dst->content_kind == VK_CONTENT_GPU &&
          ((dst->plain_alias_copy_seq && dst->plain_alias_copy_seq == dst->content_seq) ||
           (dst->plain_alias_write && dst->plain_alias_write == dst->wseq))));
}
'''
        production = src[start:end].replace('    const nvn_texlayout *a', '    ++new_geometry;\n    const nvn_texlayout *a')
        cases = r'''

static void compare_rejections(void){
    unsigned accepted=0;
    for(unsigned mask=0;mask<65536;mask++){
        vkimg_t a={.pool=1,.size=4096,.img=1,.aspect=1,.levels=1,.layers=1,.d=1,.samples=1,.w=32,.h=16,.vtype=1,.usage=3,.layout=1,.gpu_w=1,.novl=1,.plain_alias_layout={4096,4096,512,1,4,1,0},.wseq=5,.content_seq=3,.plain_alias_write=5,.content_kind=1};
        vkimg_t b=a;b.img=2;b.wseq=b.content_seq=b.plain_alias_write=0;b.gpu_w=b.content_kind=0;
        a.ovl[0]=&b;b.ovl[0]=&a;vkimg_t peer=a;
        if(mask&1)a.gpu_w=0;
        if(mask&2)a.plain_alias_write=4;
        if(mask&4)a.content_kind=2;
        if(mask&8)b.content_seq=3;
        if(mask&16)b.wseq=6;
        if(mask&32)b.gpu_w=1;
        if(mask&64)b.layout=0;
        if(mask&128)b.plain_alias_layout.tileH=2;
        if(mask&256)b.plain_alias_incomplete=1;
        if(mask&512)b.off=4;
        if(mask&1024)b.novl=2;
        if(mask&2048){a.novl=2;a.ovl[1]=&peer;peer.content_seq=4;}
        if(mask&4096)b.plain_alias_copy_seq=b.content_seq=2;
        if(mask&8192)b.content_kind=1;
        if(mask&16384)b.plain_alias_write=b.wseq=4;
        if(mask&32768)b.w=16;
        int want=reference_alias_stale(&a,&b),got=plain_alias_stale(&a,&b);assert(want==got);accepted+=got;
    }
    assert(accepted==20 && old_geometry==8192 && new_geometry==320);
}

int main(void){
    compare_rejections();
    vkimg_t a={.pool=1,.size=4096,.img=1,.aspect=1,.levels=1,.layers=1,.d=1,.samples=1,.w=32,.h=16,.vtype=1,.usage=3,.layout=1,.gpu_w=1,.novl=1,.plain_alias_layout={4096,4096,512,1,4,1,0},.wseq=5,.content_seq=3,.plain_alias_write=5,.content_kind=1};
    vkimg_t b=a;b.img=2;b.wseq=b.content_seq=b.plain_alias_write=0;b.gpu_w=b.content_kind=0;
    a.ovl[0]=&b;b.ovl[0]=&a;
    assert(plain_alias_stale(&a,&b));plain_alias_copy_locked(1,&a,&b);
    assert(copies==1 && barriers==2 && b.content_seq==3 && b.plain_alias_copy_seq==3 && b.wseq==5 && b.gpu_w && a.last_use==100 && b.last_use==100);
    assert(!plain_alias_stale(&a,&b));
    a.wseq=6;a.content_seq=4;assert(!plain_alias_stale(&a,&b)); /* binding/partial write invalidates clear proof */
    a.plain_alias_write=6;assert(plain_alias_stale(&a,&b));
    b.plain_alias_layout.tileH=2;assert(!plain_alias_stale(&a,&b));b.plain_alias_layout.tileH=1;
    b.plain_alias_incomplete=1;assert(!plain_alias_stale(&a,&b));b.plain_alias_incomplete=0;
    b.novl=2;assert(!plain_alias_stale(&a,&b));b.novl=1;
    b.content_seq=5;assert(!plain_alias_stale(&a,&b));b.content_seq=3;
    b.packaged=1;assert(!plain_alias_stale(&a,&b));b.packaged=0;
    b.layout=0;assert(!plain_alias_stale(&a,&b));b.layout=1;
    a.content_kind=2;assert(!plain_alias_stale(&a,&b));a.content_kind=1;
    b.plain_alias_copy_seq=0;assert(!plain_alias_stale(&a,&b));b.plain_alias_copy_seq=3;
    plain_alias_copy_locked(1,&a,&b);assert(copies==2 && b.content_seq==4);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+reference+production+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
