"""Graphics storage images publish only recorded writes from known baselines."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AliasGraphics(unittest.TestCase):
    def test_graphics_storage_recording(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a = src.index('static void note_storage_image(')
        helpers = ''
        if 'static void plain_alias_graphics_reset(' in src:
            h = src.index('static void plain_alias_graphics_reset(')
            helpers = src[h:src.index('\n}',src.index('static void plain_alias_graphics_written(',h))+2]+'\n'
        b = src.index('\n}',src.index('static void note_storage_image(',a))+2
        fixture = r'''#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <string.h>
typedef struct {uint64_t pool;int64_t off,size;uint64_t wseq,content_seq,plain_alias_write,guest_clear_write;int gpu_w,known;struct {unsigned bpb;} plain_alias_layout;} vkimg_t;
static unsigned samples,marks,hazards,pending_samples;
static int enabled=1;
static uint64_t g_guest_clear_revision=1;
static struct {vkimg_t *im;} P_att[9];
static vkimg_t *g_compute_images[96],*g_graphics_images[96];
static unsigned g_compute_image_count,g_graphics_image_count;
static int g_compute_image_overflow,g_graphics_image_overflow,g_graphics_alias_pending;
static int vk_tex_plain_alias_enabled(void){return enabled;}
static int vk_tex_plain_alias_compute_base(vkimg_t *im){return im->known;}
static void vk_tex_plain_alias_sample(vkimg_t *im){(void)im;samples++;}
static void plain_alias_pending_sample(vkimg_t *im){(void)im;pending_samples++;}
static void vk_tex_plain_alias_storage_hazard(vkimg_t *im){im->plain_alias_write=0;hazards++;}
static void vk_tex_mark_written(vkimg_t *im){im->wseq++;im->content_seq++;im->plain_alias_write=0;im->gpu_w=1;marks++;}
'''
        cases = r'''
int main(void){
    vkimg_t a={.pool=1,.off=0,.size=128,.wseq=10,.known=1,.plain_alias_write=10,.plain_alias_layout={4}},b=a,c=a;
    b.off=128;c.off=64;
    plain_alias_graphics_reset();note_storage_image(1,&a);note_storage_image(0,&a);
    assert(samples==1&&pending_samples==1&&g_graphics_image_count==1&&a.plain_alias_write==10&&!marks&&!hazards);
    plain_alias_graphics_written(0);assert(!marks&&!g_graphics_alias_pending);
    plain_alias_graphics_written(1);assert(marks==1&&a.plain_alias_write==11&&g_graphics_alias_pending&&g_guest_clear_revision==2);
    g_graphics_alias_pending=0;plain_alias_graphics_reset();note_storage_image(1,&a);note_storage_image(1,&b);
    plain_alias_graphics_written(1);assert(a.plain_alias_write==12&&b.plain_alias_write==11&&g_guest_clear_revision==3);
    plain_alias_graphics_reset();note_storage_image(1,&a);note_storage_image(1,&c);
    plain_alias_graphics_written(1);assert(!a.plain_alias_write&&!c.plain_alias_write&&g_guest_clear_revision==3);
    plain_alias_graphics_reset();P_att[0].im=&a;note_storage_image(1,&a);note_storage_image(1,&b);
    plain_alias_graphics_written(1);assert(!a.plain_alias_write&&b.plain_alias_write==12&&g_guest_clear_revision==4);P_att[0].im=NULL;
    plain_alias_graphics_reset();b.known=0;note_storage_image(1,&b);plain_alias_graphics_written(1);assert(!b.plain_alias_write);
    plain_alias_graphics_reset();note_storage_image(1,&a);g_graphics_image_overflow=1;plain_alias_graphics_written(1);assert(!a.plain_alias_write);
    enabled=0;plain_alias_graphics_reset();a.plain_alias_write=100;note_storage_image(1,&a);assert(!a.plain_alias_write&&hazards==1&&!g_graphics_image_count);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+helpers+src[a:b]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
