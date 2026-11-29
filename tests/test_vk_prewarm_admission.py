"""Speculative compilation is bounded and yields admission to demand and source pressure."""
import subprocess
import tempfile
import unittest
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]

class PrewarmAdmission(unittest.TestCase):
    def test_shared_slot_demand_and_quiet_sources(self):
        android = ROOT / 'nxnative/dm/android'
        source = r'''
#include <assert.h>
#include <stdio.h>
#ifdef HAVE_GATE
#include "gfx_vk_prewarm_admission.h"
#endif
int main(void) {
#ifndef HAVE_GATE
    fprintf(stderr,"no shared speculative admission gate\n"); return 1;
#else
    vk_prewarm_admission g=VK_PREWARM_ADMISSION_INIT;
    uint64_t t=1000000000;
    assert(vk_prewarm_try(&g,t,0)); // startup
    assert(!vk_prewarm_try(&g,t,0)); // second worker cannot overlap
    vk_prewarm_demand_begin(&g);
    vk_prewarm_release(&g);
    assert(!vk_prewarm_try(&g,t,0)); // active demand, no duration limit
    vk_prewarm_demand_end(&g,t);
    assert(!vk_prewarm_try(&g,t+499000000,0));
    t+=500000000;
    assert(vk_prewarm_try(&g,t,0)); vk_prewarm_release(&g);
    vk_prewarm_source(&g,1,2,t,1);
    assert(!vk_prewarm_try(&g,t,2));
    for(uint64_t i=2;i<=12;i++) {
        t+=16666667; vk_prewarm_source(&g,i,2,t,0);
        vk_prewarm_source(&g,i,2,t,0); // no duplicate credit
        assert(!vk_prewarm_try(&g,t,2));
    }
    t+=16666667; vk_prewarm_source(&g,13,2,t,0);
    assert(vk_prewarm_try(&g,t,2)); vk_prewarm_release(&g);
    assert(!vk_prewarm_try(&g,t,3)); // paused
    assert(!vk_prewarm_try(&g,t,4)); // different lifecycle
    assert(!vk_prewarm_try(&g,t+251000000,2)); // stopped source stream
    t+=16666667; vk_prewarm_source(&g,15,2,t,0); // gap resets streak
    assert(!vk_prewarm_try(&g,t,2));
    for(uint64_t i=16;i<=26;i++) {t+=16666667;vk_prewarm_source(&g,i,2,t,0);}
    assert(vk_prewarm_try(&g,t,2)); vk_prewarm_release(&g);
    vk_prewarm_source(&g,27,4,t,0);
    assert(!vk_prewarm_try(&g,t,4));
    vk_prewarm_source(&g,28,2,t,0); // stale lifecycle
    assert(!vk_prewarm_try(&g,t,4));
    vk_prewarm_window w=vk_prewarm_take_window(&g);
    assert(w.admitted==4&&w.active==1&&w.demand==2&&w.quiet==15&&w.stale==2);
    w=vk_prewarm_take_window(&g);
    assert(!w.admitted&&!w.active&&!w.demand&&!w.quiet&&!w.stale);
#endif
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'gate.c';p.write_text(source);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-o',str(exe)]
            if (android/'gfx_vk_prewarm_admission.h').exists(): cmd.append('-DHAVE_GATE')
            subprocess.run(cmd,check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
