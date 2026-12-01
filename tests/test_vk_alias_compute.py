"""Partial compute stores preserve a proven whole-image baseline, never invent one."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AliasCompute(unittest.TestCase):
    def test_compute_prefill_and_conflicting_writes(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a = src.index('static vkimg_t *g_compute_images[96];')
        b = src.index('\n}', src.index('static void compute_images_written(',a))+2
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <stddef.h>
#include <string.h>
typedef struct {uint64_t pool;int64_t off,size;uint64_t wseq,content_seq,plain_alias_write,guest_clear_write;int gpu_w,known;} vkimg_t;
static uint64_t g_guest_clear_revision=1;
static unsigned samples,marks,hazards,publishes;
static int vk_tex_plain_alias_enabled(void){return 1;}
static int vk_tex_plain_alias_compute_base(vkimg_t *im){return im->known;}
static void vk_tex_plain_alias_sample(vkimg_t *im){(void)im;samples++;}
static void vk_tex_plain_alias_storage_hazard(vkimg_t *im){im->plain_alias_write=0;hazards++;}
static void plain_alias_note_graphics_storage(vkimg_t *im){im->gpu_w=1;vk_tex_plain_alias_storage_hazard(im);}
static void vk_tex_mark_written(vkimg_t *im){im->wseq++;im->content_seq++;im->plain_alias_write=0;marks++;}
static int vk_cmd(void){return 1;}
static void vk_tex_bc_alias_publish(int cb,vkimg_t *im){(void)cb;(void)im;publishes++;}
'''
        cases = r'''
int main(void){
    vkimg_t a={.pool=1,.off=0,.size=128,.wseq=10,.known=1,.plain_alias_write=10},b=a,c=a;
    b.off=128;c.off=64;
    note_storage_image(5,&a);note_storage_image(5,&a);
    assert(samples==1 && g_compute_image_count==1);
    compute_images_written();assert(marks==1&&publishes==1&&a.plain_alias_write==11&&g_guest_clear_revision==2);
    g_compute_image_count=0;note_storage_image(5,&a);note_storage_image(5,&b);compute_images_written();
    assert(a.plain_alias_write==12&&b.plain_alias_write==11&&g_guest_clear_revision==3);
    g_compute_image_count=0;note_storage_image(5,&a);note_storage_image(5,&c);compute_images_written();
    assert(!a.plain_alias_write&&!c.plain_alias_write&&g_guest_clear_revision==3);
    g_compute_image_count=0;b.known=0;note_storage_image(5,&b);compute_images_written();assert(!b.plain_alias_write);
    a.plain_alias_write=100;note_storage_image(1,&a);assert(!a.plain_alias_write&&hazards==1);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[a:b]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
