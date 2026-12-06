"""Late exact-storage registration must not evict the only certified producer."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AliasRetention(unittest.TestCase):
    def test_bounded_group_survives_late_registration(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        a = src.index('static void evict_overlaps(')
        if 'static vkimg_t *plain_alias_registration_source(' in src:
            a = src.index('static vkimg_t *plain_alias_registration_source(')
        b = src.index('\n}',src.index('static void evict_overlaps(',a))+2
        fixture = r'''#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <string.h>
#define EVICT_KEEP 60
#define VK_CONTENT_GPU 1
#define VK_IMAGE_LAYOUT_GENERAL 1
typedef unsigned akey;
typedef struct vkimg {uint64_t pool;int64_t off,size;uint64_t used,wseq,content_seq,plain_alias_write;unsigned content_kind,gpu_w,layout,plain_alias_incomplete;struct {unsigned bpb;} plain_alias_layout;int novl;struct vkimg *ovl[8];} vkimg_t;
static vkimg_t images[10];static vkimg_t *vals[10];static akey keys[10];
static struct {unsigned cap,klen;unsigned char *keys;vkimg_t **vals;} g_by_key={10,sizeof(akey),(unsigned char*)keys,vals};
static uint64_t g_tex_frame=100,g_img_evicted;
static int enabled=1;
static int vk_tex_plain_alias_enabled(void){return enabled;}
#define nvn_hm_get(h,k) ((h)->vals[*(k)])
#define nvn_hm_del(h,k) ((h)->vals[*(k)]=NULL)
static void img_drop(vkimg_t *im){(void)im;}
static void reset(void){
    memset(images,0,sizeof images);memset(vals,0,sizeof vals);g_img_evicted=0;enabled=1;
    for(unsigned i=0;i<3;i++){keys[i]=i;vals[i]=&images[i];images[i]=(vkimg_t){.pool=1,.off=0,.size=4096,.layout=1,.plain_alias_layout={4}};}
    images[0].gpu_w=1;images[0].content_kind=1;images[0].wseq=images[0].plain_alias_write=4;images[0].content_seq=3;
    images[0].novl=1;images[0].ovl[0]=&images[1];images[1].novl=1;images[1].ovl[0]=&images[0];
    images[2].off=4096;
}
'''
        envelope = src[src.index('// Conservative per-pool envelopes.'):src.index('static void alias_link(')]
        cases = r'''
int main(void){
    reset();evict_overlaps(1,0,4096);assert(vals[0]&&vals[1]&&vals[2]&&!g_img_evicted);
    reset();enabled=0;evict_overlaps(1,0,4096);assert(!vals[0]&&!vals[1]&&vals[2]&&g_img_evicted==2);
    reset();images[1].wseq=5;evict_overlaps(1,0,4096);assert(!vals[0]&&!vals[1]);
    reset();images[1].plain_alias_incomplete=1;evict_overlaps(1,0,4096);assert(!vals[0]&&!vals[1]);
    reset();evict_overlaps(1,0,8192);assert(!vals[0]&&!vals[1]&&!vals[2]);
    reset();images[0].novl=8;evict_overlaps(1,0,4096);assert(!vals[0]&&!vals[1]);
    reset();images[0].plain_alias_write=0;evict_overlaps(1,0,4096);assert(!vals[0]&&!vals[1]);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+envelope+src[a:b]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
