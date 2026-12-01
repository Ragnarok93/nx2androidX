"""Demand-driven alias selection must honor all potentially newer overlapping writers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PlainAliasGroup(unittest.TestCase):
    def test_multiple_readers_and_newer_unknown_writer(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        a = src.index('static int plain_alias_stale(')
        b = src.index('\n}', a)+2
        base = src.index('int vk_tex_plain_alias_compute_base(')
        helper = src[base:src.index('\n}',base)+2]
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <pthread.h>
static pthread_mutex_t g_img_mu = PTHREAD_MUTEX_INITIALIZER;
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_LAYOUT_GENERAL 1
#define VK_IMAGE_VIEW_TYPE_2D 1
#define VK_IMAGE_USAGE_TRANSFER_SRC_BIT 1
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT 2
#define VK_CONTENT_GPU 1
typedef struct {uint64_t size,layer_size;uint32_t align,layers,bpb;unsigned tileH,tileD;} nvn_texlayout;
typedef struct vkimg {uint64_t pool;int64_t off,size;unsigned img,aspect,levels,layers,d,samples,w,h,vtype,usage,layout;
    int gpu_w,packaged;void *lin_mem,*rs_backing,*bc_of,*bc_draw;
    struct vkimg *ovl[8];int novl;unsigned plain_alias_incomplete,plain_alias_zeroed;
    nvn_texlayout plain_alias_layout;
    uint64_t wseq,content_seq,plain_alias_copy_seq,plain_alias_write;unsigned content_kind;} vkimg_t;
static int plain_alias_bpb(unsigned bpb){return bpb==1||bpb==2||bpb==4||bpb==8||bpb==16;}
'''
        cases = r'''
int main(void){
    vkimg_t a={.pool=1,.size=4096,.img=1,.aspect=1,.levels=1,.layers=1,.d=1,.samples=1,.w=32,.h=16,.vtype=1,.usage=3,.layout=1,.gpu_w=1,.novl=2,.plain_alias_layout={4096,4096,512,1,4,1,0},.wseq=5,.content_seq=3,.plain_alias_write=5,.content_kind=1};
    vkimg_t b=a,c=a;b.img=2;c.img=3;
    b.wseq=b.content_seq=b.plain_alias_write=0;b.gpu_w=b.content_kind=0;
    c=b;c.img=3;
    a.ovl[0]=&b;a.ovl[1]=&c;b.ovl[0]=&a;b.ovl[1]=&c;c.ovl[0]=&a;c.ovl[1]=&b;
    assert(plain_alias_stale(&a,&b));assert(plain_alias_stale(&a,&c));
    b.wseq=5;b.content_seq=b.plain_alias_copy_seq=3;b.gpu_w=1;b.content_kind=1;
    assert(!plain_alias_stale(&a,&b));assert(plain_alias_stale(&a,&c));
    b.wseq=6;b.content_seq=4;b.plain_alias_copy_seq=0;
    assert(!plain_alias_stale(&a,&c)); /* newest write lacks proof */
    b.plain_alias_write=6;assert(plain_alias_stale(&b,&c));
    b.wseq=7;assert(!plain_alias_stale(&b,&c)); /* newer provisional binding */
    b.wseq=6;b.plain_alias_incomplete=1;assert(!plain_alias_stale(&b,&c));b.plain_alias_incomplete=0;
    c.ovl[1]=0;assert(!plain_alias_stale(&b,&c));c.ovl[1]=&b;
    a.wseq=8;assert(!plain_alias_stale(&b,&c));a.wseq=5;
    assert(plain_alias_stale(&b,&a)); /* newer complete overwrite supersedes old certified data */
    a.plain_alias_write=0;assert(!plain_alias_stale(&b,&a));
    assert(vk_tex_plain_alias_compute_base(&b));
    c.wseq=b.wseq;c.content_seq=c.plain_alias_copy_seq=b.content_seq;c.gpu_w=1;c.content_kind=1;
    assert(vk_tex_plain_alias_compute_base(&c));
    b.wseq++;assert(!vk_tex_plain_alias_compute_base(&c));b.wseq--;
    c.packaged=1;assert(!vk_tex_plain_alias_compute_base(&c));c.packaged=0;
    c.plain_alias_incomplete=1;assert(!vk_tex_plain_alias_compute_base(&c));c.plain_alias_incomplete=0;
    b.plain_alias_write=0;assert(!vk_tex_plain_alias_compute_base(&c));
    a.gpu_w=b.gpu_w=c.gpu_w=0;a.wseq=b.wseq=c.wseq=0;
    a.content_seq=b.content_seq=c.content_seq=0;
    a.content_kind=b.content_kind=c.content_kind=0;
    a.plain_alias_write=b.plain_alias_write=c.plain_alias_write=0;
    a.plain_alias_zeroed=1;
    assert(vk_tex_plain_alias_compute_base(&a));
    assert(!vk_tex_plain_alias_compute_base(&b)); /* no recorded initialization */
    b.wseq=1;assert(!vk_tex_plain_alias_compute_base(&a));b.wseq=0;
    c.content_seq=1;assert(!vk_tex_plain_alias_compute_base(&a));c.content_seq=0;
    b.gpu_w=1;assert(!vk_tex_plain_alias_compute_base(&a));b.gpu_w=0;
    a.packaged=1;assert(!vk_tex_plain_alias_compute_base(&a));a.packaged=0;
    a.gpu_w=1;assert(!vk_tex_plain_alias_compute_base(&a));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[a:b]+helper+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-pthread',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
