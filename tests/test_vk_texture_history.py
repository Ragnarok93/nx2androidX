"""Replay-visible texture registration history, without game assets."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / 'nxnative/dm/android'


class TextureHistory(unittest.TestCase):
    def test_coalescing_retirement_and_exact_lookup(self):
        source = r'''#include <assert.h>
#include <stdint.h>
typedef struct { int swizzle; } tex_t;
typedef struct { int layer; } view_t;
#include "gfx_vk_texture_history.h"
static void check(treg_t *r,uint64_t job,int sw,int layer) {
    const treg_ver *p=treg_resolve(r,job);
    assert(p && p->ok && p->t.swizzle==sw && p->has_v && p->v.layer==layer);
}
int main(void) {
    treg_t r={0};uint64_t bytes=0; tex_t t={1};view_t v={10};
    assert(!treg_resolve(&r,1));
    assert(treg_replace(&r,&t,&v,0,0,&bytes));
    for(int i=2;i<100;i++){t.swizzle=i;v.layer=i*10;assert(treg_replace(&r,&t,&v,1,0,&bytes));}
    assert(r.nold==1);check(&r,1,1,10);check(&r,2,99,990);
    for(uint64_t s=2;s<=40;s++){t.swizzle=(int)s+100;v.layer=t.swizzle*10;assert(treg_replace(&r,&t,&v,s,0,&bytes));}
    assert(r.nold==40);check(&r,1,1,10);check(&r,2,99,990);
    for(uint64_t s=2;s<=40;s++)check(&r,s+1,(int)s+100,((int)s+100)*10);
    assert(treg_replace(&r,NULL,NULL,41,20,&bytes));assert(r.nold==21);
    assert(treg_replace(&r,&t,&v,42,20,&bytes));
    const treg_ver *missing=treg_resolve(&r,42);assert(missing && !missing->ok);
    check(&r,43,140,1400);assert(!treg_resolve(&r,20));
    assert(treg_replace(&r,&t,&v,43,43,&bytes));assert(!r.nold&&!r.cap&&!bytes);
    check(&r,44,140,1400);check(&r,0,140,1400);
    treg_t late={0};assert(treg_replace(&late,&t,&v,50,49,&bytes));assert(!treg_resolve(&late,50));check(&late,51,140,1400);
    assert(!treg_replace(&late,&t,&v,49,49,&bytes));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(source)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(ANDROID),
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)

    def test_production_wiring(self):
        tex = (ANDROID / 'gfx_vk_tex.c').read_text()
        hle = (ROOT / 'nxnative/dm/gfx/nvn/hle_nvn.c').read_text()
        self.assertIn('treg_replace(r,t,v,seq,nvn_jobs_completed(),&g_treg_history_bytes)', tex)
        self.assertIn('treg_resolve(entry,job)', tex)
        completion = hle.split('static void replay_complete_job(void) {', 1)[1].split('\n}', 1)[0]
        self.assertIn('uint64_t done = g_job_done + 1;', completion)
        self.assertLess(completion.index('g_job_fence[done % JOB_RING] = mtl_last_fence();'),
                        completion.index('__atomic_store_n(&g_job_done, done, __ATOMIC_RELEASE);'))
        self.assertIn('__atomic_load_n(&g_job_done,__ATOMIC_ACQUIRE)', hle)
