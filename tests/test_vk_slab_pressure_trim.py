"""Idle slab pressure retirement: no premature destruction or unbounded trim."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]
class SlabPressureTrim(unittest.TestCase):
    def test_idle_retired_slabs_only(self):
        source = (ROOT / "nxnative/dm/android/gfx_vk_core.c").read_text()
        start = source.index("static void slab_pressure_trim(int critical) {")
        fn = source[start:source.index("\n}", start)+2]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#define SLAB_NCLS 2
#define SLAB_SLOTS 512
typedef struct slab_t { struct slab_t *next; uint32_t nslot,nfree,idle_observations; uint64_t fence[SLAB_SLOTS]; } slab_t;
static slab_t *g_slab[SLAB_NCLS];
static pthread_mutex_t g_slab_mu=PTHREAD_MUTEX_INITIALIZER;
static uint64_t done;
static unsigned queued;
static slab_t *retired[8];
static uint64_t vk_fence_done(void){return done;}
static void slab_defer_destroy(slab_t *s){assert(!pthread_mutex_trylock(&g_slab_mu));pthread_mutex_unlock(&g_slab_mu);assert(queued<8);retired[queued++]=s;}
''' + fn + r'''
int main(void){
    slab_t busy={.nslot=2,.nfree=1}, fenced={.nslot=2,.nfree=2,.fence={0,10}}, idle={.nslot=2,.nfree=2,.fence={1,2}};
    idle.next=&fenced;fenced.next=&busy;g_slab[0]=&idle;done=9;
    slab_pressure_trim(1);assert(!queued && idle.idle_observations==1 && !fenced.idle_observations);
    slab_pressure_trim(0);assert(!idle.idle_observations);
    slab_pressure_trim(1);assert(!queued);
    slab_pressure_trim(1);assert(queued==1&&retired[0]==&idle&&g_slab[0]==&fenced);
    done=10;slab_pressure_trim(1);assert(queued==1);slab_pressure_trim(1);assert(queued==2&&retired[1]==&fenced&&g_slab[0]==&busy);
    slab_t storage[5]={0};for(int i=0;i<5;i++){storage[i].nslot=storage[i].nfree=1;storage[i].next=g_slab[1];g_slab[1]=&storage[i];}
    slab_pressure_trim(1);assert(queued==2);slab_pressure_trim(1);assert(queued==6&&g_slab[1]);slab_pressure_trim(1);assert(queued==7&&!g_slab[1]);
    assert(g_slab[0]==&busy);puts("slab trim eligibility, hysteresis, bounded detach PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)/"case.c"
            p.write_text(code)
            exe = p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-pthread",
                            "-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_retirement_wiring(self):
        source = (ROOT / "nxnative/dm/android/gfx_vk_core.c").read_text()
        self.assertIn("slab_pressure_trim(budget == 0)",source)
        self.assertIn("static void slab_defer_destroy(slab_t *s) { df_add(8, s, NULL); }",source)
        self.assertIn("else if (d->kind == 8) slab_destroy_retired(d->a);",source)
        destroy=source.split("static void slab_destroy_retired(slab_t *s) {",1)[1].split("\n}",1)[0]
        self.assertLess(destroy.index("AHardwareBuffer_release(s->ahb)"),destroy.index("g_slab_bytes -= s->allocation_bytes"))
        deletion=source.split("void mtl_pool_del(const void *mem) {",1)[1].split("\n}",1)[0]
        self.assertLess(deletion.index("pool_restore_pages(&span,nested)"),deletion.index("vk_tbuf_drop_pool(p.serial)"))
        self.assertLess(deletion.index("vk_tbuf_drop_pool(p.serial)"),deletion.index("slab_give(p.slab"))
