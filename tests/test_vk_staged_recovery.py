"""Automatic staged FSR respects LSFG and temporal quality recovery ownership."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class StagedRecovery(unittest.TestCase):
    def run_case(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-pthread",
                "-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(A),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_existing_recovery_priority(self):
        self.run_case(r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_quality_recovery.h"
#define MS(x) (UINT64_C(1000000)*(x))
int main(void){
 dm_quality_recovery p=DM_QUALITY_RECOVERY_INIT;
 assert(dm_quality_recovery_staged_begin(&p,MS(1)));
 assert(!dm_quality_recovery_staged_begin(&p,MS(2)));
 assert(!dm_quality_recovery_fg_begin(&p,MS(3)));
 assert(!dm_quality_recovery_temporal_begin(&p,MS(4)));
 assert(!dm_quality_recovery_claim(&p,MS(5),4000));
 dm_quality_recovery_staged_finish(&p);
 assert(!dm_quality_recovery_staged_begin(&p,MS(6)));
 assert(dm_quality_recovery_fg_begin(&p,MS(7)));
 dm_quality_recovery_fg_busy(&p,0);
 assert(!dm_quality_recovery_staged_begin(&p,MS(8)));
 assert(dm_quality_recovery_temporal_begin(&p,MS(9)));
 dm_quality_recovery_temporal_finish(&p,MS(10),4000);
 assert(!dm_quality_recovery_staged_begin(&p,MS(4009)));
 assert(dm_quality_recovery_staged_begin(&p,MS(4010)));
 dm_quality_recovery_hold(&p,MS(4011),12000);
 dm_quality_recovery_staged_finish(&p);
 assert(!dm_quality_recovery_staged_begin(&p,MS(16010)));
 assert(dm_quality_recovery_staged_begin(&p,MS(16011)));
 dm_quality_recovery_staged_finish(&p);
 for(unsigned i=0;i<10000;i++){
  uint64_t now=MS(17000)+MS(1000)*i;
  assert(dm_quality_recovery_staged_begin(&p,now));
  if(i&1) assert(!dm_quality_recovery_fg_begin(&p,now+1));
  else assert(!dm_quality_recovery_temporal_begin(&p,now+1));
  dm_quality_recovery_staged_finish(&p);
  assert(!dm_quality_recovery_staged_begin(&p,now+2));
  if(i&1){assert(dm_quality_recovery_fg_begin(&p,now+3));dm_quality_recovery_fg_busy(&p,0);}
  else {assert(dm_quality_recovery_temporal_begin(&p,now+3));dm_quality_recovery_temporal_finish(&p,now+4,0);}
 }
 assert(!dm_quality_recovery_staged_begin(&p,UINT64_MAX));
 puts("10000 staged/peer handoffs, exclusion, live waiter priority and safety hold PASS");
}
''')

    def test_replay_fence_ownership(self):
        s=(A/"gfx_vk_exec.c").read_text()
        end=s.index("} guest_staged_recovery;")+len("} guest_staged_recovery;")
        start=s.rindex("static struct {",0,end)
        body=s[start:s.index("static int guest_staged_choose(",end)]
        self.run_case(r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_quality_recovery.h"
static dm_quality_recovery gate=DM_QUALITY_RECOVERY_INIT;
static uint64_t now=1,done;
static uint64_t vk_fence_done(void){return done;}
static int vk_quality_recovery_staged_begin(void){return dm_quality_recovery_staged_begin(&gate,now);}
static void vk_quality_recovery_staged_finish(void){dm_quality_recovery_staged_finish(&gate);}
''' + body + r'''
int main(void){
 assert(guest_staged_recovery_begin());
 assert(!guest_staged_recovery_begin());
 guest_staged_recovery_collect();assert(gate.staged_busy);
 guest_staged_recovery_submit(10);
 guest_staged_recovery_submit(11);assert(guest_staged_recovery.fence==10);
 done=9;guest_staged_recovery_collect();assert(gate.staged_busy);
 assert(!dm_quality_recovery_fg_begin(&gate,++now));
 done=10;guest_staged_recovery_collect();assert(!gate.staged_busy&&!guest_staged_recovery.reserved);
 assert(!guest_staged_recovery_begin());
 assert(dm_quality_recovery_fg_begin(&gate,++now));dm_quality_recovery_fg_busy(&gate,0);
 assert(guest_staged_recovery_begin());guest_staged_recovery_submit(12);
 done=12;guest_staged_recovery_collect();assert(!gate.staged_busy);
 puts("replay ownership through final fence, duplicate submit, peer priority PASS");
}
''')
        choose=s.split("static int guest_staged_choose(",1)[1].split("\n}",1)[0]
        self.assertLess(choose.index("if (guest_staged_enabled()!=2) return 1;"),choose.index("guest_staged_recovery_collect()"))
        self.assertLess(choose.index("if (!guest_staged_recovery_begin()) return 0;"),choose.index("vkCmdResetQueryPool("))
        self.assertIn("guest_staged_recovery_submit(fence);",s)
        self.assertIn("if (source_ticket) guest_staged_recovery_collect();",s)
