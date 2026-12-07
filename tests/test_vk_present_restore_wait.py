"""Native presentation restoration needs guest completion, not host retirement."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class PresentRestoreWait(unittest.TestCase):
    def test_restore_before_exposure_without_host_retirement(self):
        src = (ROOT / 'nxnative/dm/android/gfx_vk_tex.c').read_text()
        a = src.index('vkimg_t *vk_tex_for_present(')
        body = src[a:src.index('\n}', a)+2]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
typedef struct {int dummy;} tex_t;
typedef struct {int rs_presented,scaled;} vkimg_t;
typedef struct {int dummy;} nx_rs_draw_extent;
enum {NX_RO_PRESENT=1};
static vkimg_t im;
static int overlap,open,begin_ok,wait_ok,restores,commits,gets,waits;
static void reset(int alias,int scaled,int already_open,int success){
    im=(vkimg_t){0,scaled};overlap=alias;open=already_open;begin_ok=1;
    wait_ok=success;restores=commits=gets=waits=0;
}
static int vk_rs_cache_has_scaled(void){return overlap||im.scaled;}
static int vk_rs_preflight_view(const tex_t *t,void *v,int mode,nx_rs_draw_extent *e){(void)t;(void)v;(void)mode;(void)e;return overlap?2:1;}
static int vk_sub_open(void){return open;}
void mtl_sub_begin(void){assert(!open);open=begin_ok;}
uint64_t mtl_sub_commit(void){assert(open);open=0;return ++commits;}
int mtl_wait(uint64_t f,uint64_t ns){(void)f;(void)ns;return 0;}
int mtl_wait_guest(uint64_t f,uint64_t ns){assert(f==(uint64_t)commits&&ns==UINT64_MAX&&!im.rs_presented);waits++;return wait_ok;}
static int vk_rs_cache_restore_all(void){assert(open&&!gets);restores++;im.scaled=0;return 1;}
static int vk_rs_require_native(vkimg_t *p){assert(open&&p==&im);restores++;p->scaled=0;return 1;}
static vkimg_t *vk_tex_get(const tex_t *t,int mode){(void)t;(void)mode;gets++;return &im;}
static int vk_rs_tracking(void){return 0;}
static void vk_rs_note(vkimg_t *p,int mode){(void)p;(void)mode;}
static int rs_is_scaled(vkimg_t *p){return p->scaled;}
static void die(const char *s){(void)s;abort();}
''' + body + r'''
int main(void){
    tex_t t={0};
    reset(1,1,0,1);assert(vk_tex_for_present(&t)==&im&&im.rs_presented&&!im.scaled&&restores==1&&gets==1&&waits==1&&commits==1);
    reset(0,1,0,1);assert(vk_tex_for_present(&t)==&im&&im.rs_presented&&!im.scaled&&restores==1&&gets==1&&waits==1&&commits==1);
    reset(1,1,0,0);assert(!vk_tex_for_present(&t)&&!im.rs_presented&&!gets&&waits==1);
    reset(0,1,0,0);assert(!vk_tex_for_present(&t)&&!im.rs_presented&&gets==1&&waits==1);
    reset(0,1,1,1);assert(vk_tex_for_present(&t)==&im&&open&&!commits&&!waits&&restores==1);
    reset(0,0,0,1);assert(vk_tex_for_present(&t)==&im&&!commits&&!waits&&!restores);
    reset(1,1,0,1);begin_ok=0;assert(!vk_tex_for_present(&t)&&!gets&&!restores&&!waits);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'case.c'
            p.write_text(code)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
