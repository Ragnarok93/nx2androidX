"""Cached sampled bindings must still observe new alias producer certificates."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AliasDescriptorCache(unittest.TestCase):
    def test_cached_binding_and_memo_revision(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a = src.index('        if (storage) note_storage_image(st, g_tvc[ck].im);')
        # Every view-cache hit must re-collect the resource range, just as
        # vk_tex_view_as does on a miss. Otherwise a changed descriptor set
        # can appear not to read an attachment at the next NVN order barrier.
        b = src.index('        if (vk_rs_tracking()) resolution_note_binding', a)
        c = src.index('    uint64_t initial_clear_revision = ') if '    uint64_t initial_clear_revision = ' in src else src.index('    uint64_t clear_revision = ')
        d = src.index('\n', src.index('uint64_t clear_revision = ',c))
        fixture = r'''#include <stdint.h>
#include <assert.h>
static struct {int im;} g_tvc[1]={{42}};
static uint64_t g_guest_clear_revision=7;
static int enabled, writes, samples,bc_samples, watched;
static void vk_watch(int im,const char *what){assert(im==42&&what[0]=='s');watched++;}
static int vk_tex_plain_alias_enabled(void){return enabled;}
static void vk_tex_plain_alias_sample(int im){assert(im==42);if(enabled)samples++;}
static void vk_tex_bc_alias_sample(int im){assert(im==42);bc_samples++;}
static void plain_alias_pending_sample(int im){assert(im==42);}
static void note_storage_image(int st,int im){assert(st==1 && im==42);writes++;}
static void cache_hit(int storage){int st=1,ck=0;
'''
        cases = r'''
}
static uint64_t memo_revision(void){
''' + src[c:d] + r'''
    assert(initial_clear_revision==g_guest_clear_revision);return clear_revision;
}
int main(void){
    cache_hit(0);assert(!samples && !writes && !memo_revision() && watched==1);
    enabled=1;cache_hit(0);assert(samples==1 && !writes && memo_revision()==7);
    cache_hit(1);assert(samples==1 && writes==1 && bc_samples==2 && watched==3);
    g_guest_clear_revision++;assert(memo_revision()==8);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[a:b]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function',
                            '-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
