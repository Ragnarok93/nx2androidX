"""CPU and GPU reconstruction pressure must refer to the requested source."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
class ReplayPressure(unittest.TestCase):
    def test_independent_known_bits_and_source_identity(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_replay_work.h"
int main(void){
#ifndef REPLAY_PRESSURE
    fprintf(stderr,"source ledger lacks correlated CPU/GPU pressure\n");return 1;
#else
    vk_replay_work w=VK_REPLAY_WORK_INIT;
    uint32_t cpu=99,gpu=99;
    assert(vk_replay_work_submit(&w)==1);
    vk_replay_work_close_sample(&w,1,1,5000000,1);
    assert(vk_replay_work_submit(&w)==2);
    vk_replay_work_close_sample(&w,2,1,17000000,1);
    assert(vk_replay_work_load_us(&w,1,&cpu,&gpu)==VK_REPLAY_LOAD_CPU);
    assert(cpu==5000&&gpu==0); // producer is ahead, not source 2's 17 ms
    vk_replay_work_complete(&w,2,21000000,1);
    assert(vk_replay_work_load_us(&w,1,&cpu,&gpu)==VK_REPLAY_LOAD_CPU&&gpu==0);
    vk_replay_work_complete(&w,1,8000000,1);
    assert(vk_replay_work_load_us(&w,1,&cpu,&gpu)==3&&cpu==5000&&gpu==8000);
    assert(vk_replay_work_load_us(&w,2,&cpu,&gpu)==3&&cpu==17000&&gpu==21000);
    // Failed GPU timing cannot erase a correctly attributed CPU measurement.
    assert(vk_replay_work_submit(&w)==3);vk_replay_work_close_sample(&w,3,1,7000000,1);
    vk_replay_work_complete(&w,3,9000000,0);
    assert(vk_replay_work_load_us(&w,3,&cpu,&gpu)==VK_REPLAY_LOAD_CPU&&cpu==7000&&gpu==0);
    // External GL and inconsistent boundaries are unknown, not zero-cost evidence.
    vk_replay_work_close_sample(&w,4,0,2000000,1);
    assert(!vk_replay_work_load_us(&w,4,&cpu,&gpu)&&!cpu&&!gpu);
    vk_replay_work_close_sample(&w,6,1,2000000,1);
    assert(!vk_replay_work_load_us(&w,5,&cpu,&gpu));assert(!vk_replay_work_load_us(&w,6,&cpu,&gpu));
    assert(vk_replay_work_submit(&w)==7);vk_replay_work_close_sample(&w,7,1,0,0);
    vk_replay_work_complete(&w,7,4000000,1);
    assert(vk_replay_work_load_us(&w,7,&cpu,&gpu)==VK_REPLAY_LOAD_GPU&&cpu==0&&gpu==4000);
    for(uint64_t t=8;t<=65;t++)vk_replay_work_close_sample(&w,t,1,UINT64_MAX,1);
    assert(!vk_replay_work_load_us(&w,1,&cpu,&gpu)&&!cpu&&!gpu);
    assert(vk_replay_work_load_us(&w,65,&cpu,&gpu)==VK_REPLAY_LOAD_CPU&&cpu==UINT32_MAX);
#endif
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-o',str(exe)]
            if 'vk_replay_work_load_us(' in (android/'gfx_vk_replay_work.h').read_text():cmd.append('-DREPLAY_PRESSURE')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
