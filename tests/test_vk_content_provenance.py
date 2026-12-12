"""Recorded writes have separate provenance from provisional attachment binding."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ContentProvenance(unittest.TestCase):
    def test_binding_and_recorded_write_generations(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        start = src.index('static uint64_t g_wseq')
        end = src.index('\n}', src.index('void vk_tex_mark_written(', start)) + 2
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <stddef.h>
enum { VK_CONTENT_GPU = 1, VK_CONTENT_CPU = 2 };
uint64_t g_tex_gen=1;
typedef struct {int gpu_w;uint64_t bc4_mask_seq,wseq,content_seq,plain_alias_write;unsigned content_kind;} vkimg_t;
'''
        if 'static void vk_tex_mark_bound(' not in src:
            fixture += '#define vk_tex_mark_bound vk_tex_mark_written\n'
        cases = r'''
int main(void){
    vkimg_t a={0},b={0};
    a.bc4_mask_seq=4;
    vk_tex_mark_bound(&a);assert(a.gpu_w && a.wseq==1 && !a.content_seq);
    assert(!a.bc4_mask_seq && g_tex_gen==2);
    vk_tex_mark_written(&b);assert(b.gpu_w && b.wseq==2 && b.content_seq==1 && b.content_kind==VK_CONTENT_GPU);
    vk_tex_mark_bound(&b);assert(b.wseq==3 && b.content_seq==1);
#ifdef HAS_CONTENT
    a.plain_alias_write=1;a.bc4_mask_seq=9;
    vk_tex_note_content_write(&a,VK_CONTENT_CPU);assert(a.content_seq==2 && a.content_kind==VK_CONTENT_CPU && a.wseq==1 && !a.plain_alias_write);
    assert(!a.bc4_mask_seq && g_tex_gen==3);
    a.plain_alias_write=1;
    vk_tex_note_content_write(&a,VK_CONTENT_GPU);assert(a.content_seq==3 && a.content_kind==VK_CONTENT_GPU && a.wseq==1 && !a.plain_alias_write);
    vk_tex_note_content_write(NULL,VK_CONTENT_GPU);
    vk_tex_mark_written(&b);assert(b.content_seq==4 && b.wseq==4);
#endif
    return 0;
}'''
        if 'void vk_tex_note_content_write(' in src:
            fixture += '#define HAS_CONTENT 1\n'
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
