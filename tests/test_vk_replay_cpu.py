"""Replay CPU intervals are independent from wall time and lifecycle-safe."""
import subprocess, tempfile, unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
class ReplayCpu(unittest.TestCase):
    def test_source_interval_sum_and_invalid_samples(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#ifdef HAVE_REPLAY_CPU
#include "gfx_vk_replay_cpu.h"
#endif
int main(void) {
#ifndef HAVE_REPLAY_CPU
    fprintf(stderr,"missing productive replay CPU accumulator\n");return 1;
#else
    vk_replay_cpu c={0};uint64_t ns=99;
    assert(!vk_replay_cpu_take(&c,2,&ns)&&!ns);
    vk_replay_cpu_add(&c,2,2,1000000,4000000);
    vk_replay_cpu_add(&c,2,2,9000000,11000000);
    assert(vk_replay_cpu_take(&c,2,&ns)&&ns==5000000);
    assert(!vk_replay_cpu_take(&c,2,&ns)&&!ns);
    vk_replay_cpu_add(&c,2,2,100,100); // known zero CPU interval
    assert(vk_replay_cpu_take(&c,2,&ns)&&!ns);
    vk_replay_cpu_add(&c,2,2,100,200);
    vk_replay_cpu_add(&c,2,2,-1,400); // failed clock poisons source, not zero
    vk_replay_cpu_add(&c,2,2,400,500);
    assert(!vk_replay_cpu_take(&c,2,&ns)&&!ns);
    vk_replay_cpu_add(&c,2,2,100,200);
    assert(!vk_replay_cpu_take(&c,4,&ns)&&!ns); // pause before boundary
    vk_replay_cpu_add(&c,4,6,100,200); // hold/resume during replay
    assert(!vk_replay_cpu_take(&c,6,&ns));
    vk_replay_cpu_add(&c,6,6,200,100); // backwards clock
    assert(!vk_replay_cpu_take(&c,6,&ns));
    vk_replay_cpu_add(&c,6,6,0,INT64_MAX);
    vk_replay_cpu_add(&c,6,6,0,INT64_MAX);
    vk_replay_cpu_add(&c,6,6,0,2);
    assert(!vk_replay_cpu_take(&c,6,&ns));
    vk_replay_cpu_add(&c,6,6,10,20);
    assert(vk_replay_cpu_take(&c,6,&ns)&&ns==10);
#endif
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(android),str(p),'-o',str(exe)]
            if (android/'gfx_vk_replay_cpu.h').exists():cmd.append('-DHAVE_REPLAY_CPU')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
