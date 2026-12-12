"""Alias registration must not overflow or certify malformed storage spans."""
from pathlib import Path
import subprocess,tempfile,unittest

A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class AliasRangeSafety(unittest.TestCase):
    def test_malformed_and_valid_neighbors(self):
        src=(A/'gfx_vk_tex.c').read_text()
        a=src.index('typedef struct { uint64_t pool; int64_t lo,hi; int valid,nonempty,unsafe; } alias_envelope;')
        invalidate=src[src.index('static void bc4_mask_invalidate('):src.index('void vk_tex_note_content_write(')]
        fn=invalidate+src[a:src.index('static void alias_unlink(',a)]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#define NX_RO_ALIAS 1
static uint64_t g_tex_gen=1;
typedef struct vkimg {uint64_t bc4_mask_seq;uint64_t pool;int64_t off,size;unsigned novl,plain_alias_incomplete,notes;struct vkimg *ovl[8];} vkimg_t;
static struct {unsigned valid;}g_alias_slots;
static vkimg_t *vals[3];static struct {unsigned cap;vkimg_t **vals;}g_by_key={3,vals};
static int vk_rs_tracking(void){return 1;}
static void vk_rs_note(vkimg_t *im,unsigned flag){assert(flag==1);im->notes++;}
'''+fn+r'''
int main(void){
    vkimg_t a={.pool=1,.off=8,.size=16},b={.pool=1,.off=INT64_MAX-1,.size=4},c={.pool=1,.off=12,.size=8};
    a.bc4_mask_seq=7;
    vals[0]=&a;alias_link(&b);
    assert(!a.bc4_mask_seq&&g_tex_gen==2);
    assert(!a.novl&&!b.novl&&a.plain_alias_incomplete&&b.plain_alias_incomplete&&a.notes==1&&b.notes==1);
    a.bc4_mask_seq=8;
    vals[1]=&b;alias_link(&c);
    assert(!a.bc4_mask_seq&&g_tex_gen==3);
    assert(a.novl==1&&c.novl==1&&a.ovl[0]==&c&&c.ovl[0]==&a&&c.plain_alias_incomplete&&!b.novl);
    puts("alias invalid range PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
