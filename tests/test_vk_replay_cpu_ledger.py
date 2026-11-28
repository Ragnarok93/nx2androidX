"""Source ledger keeps productive CPU distinct from elapsed replay and GPU work."""
import subprocess, tempfile, unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
class ReplayCpuLedger(unittest.TestCase):
    def test_independent_validity_and_ticket(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_replay_work.h"
int main(void) {
#ifndef HAVE_CPU_LEDGER
    fprintf(stderr,"no productive CPU source ledger\n");return 1;
#else
    vk_replay_work w=VK_REPLAY_WORK_INIT;uint64_t ns=99;uint32_t cpu,gpu;
    assert(vk_replay_work_submit(&w)==1);
    vk_replay_work_close_cpu(&w,1,1,10000000,1,4000000,1);
    assert(vk_replay_work_active_cpu_ns(&w,1,&ns)&&ns==4000000);
    assert(vk_replay_work_load_us(&w,1,&cpu,&gpu)==VK_REPLAY_LOAD_CPU&&cpu==10000);
    vk_replay_work_complete(&w,1,9000000,0);
    assert(vk_replay_work_active_cpu_ns(&w,1,&ns)&&ns==4000000);
    vk_replay_work_close_cpu(&w,2,1,5000000,1,0,1);
    assert(vk_replay_work_active_cpu_ns(&w,2,&ns)&&!ns);
    vk_replay_work_close_cpu(&w,3,1,5000000,1,0,0);
    assert(!vk_replay_work_active_cpu_ns(&w,3,&ns)&&!ns);
    vk_replay_work_close_cpu(&w,5,1,5000000,1,1000000,1);
    assert(!vk_replay_work_active_cpu_ns(&w,5,&ns));
    vk_replay_work_close_cpu(&w,6,0,5000000,1,1000000,1);
    assert(!vk_replay_work_active_cpu_ns(&w,6,&ns));
    for(uint64_t t=7;t<=65;t++)vk_replay_work_close_cpu(&w,t,1,5000000,1,1000000,1);
    assert(!vk_replay_work_active_cpu_ns(&w,1,&ns));
    assert(vk_replay_work_active_cpu_ns(&w,65,&ns)&&ns==1000000);
#endif
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-o',str(exe)]
            if 'vk_replay_work_active_cpu_ns(' in (android/'gfx_vk_replay_work.h').read_text():cmd.append('-DHAVE_CPU_LEDGER')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
