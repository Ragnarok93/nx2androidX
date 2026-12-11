"""Delayed source-boundary notifications must not rewind the timing ledger."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class ReplayStaleBoundary(unittest.TestCase):
    def test_stale_and_forward_gap(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "gfx_vk_replay_work.h"
int main(void){unsigned checks=0;
 for(unsigned age=1;age<=128;age++)for(unsigned replay=0;replay<2;replay++)for(unsigned live=0;live<2;live++){
  vk_replay_work w=VK_REPLAY_WORK_INIT;
  for(uint64_t t=1;t<=129;t++){
   assert(vk_replay_work_submit_at(&w,t+100)==t);
   vk_replay_work_complete(&w,t,1000000,1);
   vk_replay_work_close_cpu(&w,t,1,2000000,1,1000000,1);
  }
  if(live)assert(vk_replay_work_submit_at(&w,999)==130);
  vk_replay_work_slot snapshot[VK_REPLAY_WORK_SLOTS];memcpy(snapshot,w.slots,sizeof snapshot);
  vk_replay_work_close_cpu(&w,130-age,replay,999,1,777,1);
  assert(w.current==130);assert(!memcmp(snapshot,w.slots,sizeof snapshot));
  vk_replay_work_close_cpu(&w,0,replay,999,1,777,1);
  assert(w.current==130);assert(!memcmp(snapshot,w.slots,sizeof snapshot));
  vk_replay_work_close_cpu(&w,UINT64_MAX,replay,999,1,777,1);
  assert(w.current==130);assert(!memcmp(snapshot,w.slots,sizeof snapshot));
  assert(vk_replay_work_submit_at(&w,1000)==130);
  vk_replay_work_complete(&w,130,1000000,1);
  if(live)vk_replay_work_complete(&w,130,1000000,1);
  vk_replay_work_close_cpu(&w,130,1,3000000,1,2000000,1);
  vk_replay_work_slot *s=&w.slots[130%VK_REPLAY_WORK_SLOTS];
  assert(w.current==131&&s->bound&&!s->invalid&&!s->pending&&s->cpu_ns==3000000&&s->active_cpu_ns==2000000);
  uint32_t cpu,gpu;assert(vk_replay_work_load_us(&w,130,&cpu,&gpu)==3);
  assert(cpu==3000&&gpu==(live?2000:1000));
  vk_replay_dependency dep=vk_replay_work_dependency(&w,130);
  assert(dep.last_serial==1000&&!dep.pending&&dep.submits==(live?2u:1u)&&dep.recent_ns==1000000);
  pthread_mutex_destroy(&w.mu);checks++;
 }
 for(unsigned gap=1;gap<=128;gap++){
  vk_replay_work w=VK_REPLAY_WORK_INIT;assert(vk_replay_work_submit_at(&w,10)==1);
  vk_replay_work_close_cpu(&w,1+gap,1,999,1,777,1);
  assert(w.current==2+gap);assert(w.slots[(1+gap)%VK_REPLAY_WORK_SLOTS].invalid);
  assert(!w.slots[(1+gap)%VK_REPLAY_WORK_SLOTS].bound);
  assert(vk_replay_work_submit_at(&w,11)==2+gap);
  pthread_mutex_destroy(&w.mu);checks++;
 }
 printf("%u stale-boundary and forward-gap cases PASS\n",checks);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
