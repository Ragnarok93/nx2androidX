"""Paired, retired staged-vs-fused GPU costs gate the experimental auto mode."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class EasuPolicy(unittest.TestCase):
    def test_paired_cost_controller(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_easu_policy.h"
static void pair(dm_easu_policy *p,uint64_t t,unsigned f,unsigned s){assert(dm_easu_policy_probe(p,t)==DM_EASU_FUSED);dm_easu_policy_observe(p,p->generation,t,DM_EASU_FUSED,f);assert(dm_easu_policy_probe(p,t+1)==DM_EASU_STAGED);dm_easu_policy_observe(p,p->generation,t+1,DM_EASU_STAGED,s);}
int main(void){dm_easu_policy p={0};dm_easu_policy_workload(&p,1);uint64_t gen=p.generation;assert(!p.preferred);for(unsigned i=0;i<4;i++){pair(&p,2*i+1,2000,1200);assert(p.preferred==(i==3));}assert(dm_easu_policy_probe(&p,9)==DM_EASU_NONE);assert(dm_easu_policy_probe(&p,128)==DM_EASU_FUSED);pair(&p,128,1800,3000);assert(!p.preferred&&p.retry_after==249);assert(dm_easu_policy_probe(&p,248)==DM_EASU_NONE);assert(dm_easu_policy_probe(&p,249)==DM_EASU_FUSED);dm_easu_policy_workload(&p,2);assert(p.generation!=gen&&!p.retry_after&&!p.preferred);dm_easu_policy_observe(&p,gen,250,DM_EASU_FUSED,1000);assert(!p.baseline);for(unsigned i=0;i<4;i++)pair(&p,251+i*2,1000,950);assert(!p.preferred);dm_easu_policy_workload(&p,3);for(unsigned i=0;i<4;i++)pair(&p,300+i*2,2000,i==1?1950:1300);assert(p.preferred);dm_easu_policy_block(&p,400);assert(!p.preferred&&dm_easu_policy_probe(&p,519)==DM_EASU_NONE);dm_easu_policy_workload(&p,4);dm_easu_policy_observe(&p,p.generation,520,DM_EASU_FUSED,0);assert(!p.preferred&&p.retry_after==640);dm_easu_policy_workload(&p,5);pair(&p,UINT64_MAX-1,2000,3000);assert(p.retry_after==UINT64_MAX);puts("paired wins, hysteresis, cooldown, pressure, stale generation, invalid timing and overflow PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(A),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
    def test_replay_query_contract(self):
        s=(A/"gfx_vk_exec.c").read_text()
        collect=s.split("static void guest_staged_timing_collect(",1)[1].split("\n}",1)[0]
        self.assertLess(collect.index("easu_timing.fence>vk_fence_done()"),collect.index("vkGetQueryPoolResults("))
        self.assertNotIn("VK_QUERY_RESULT_WAIT_BIT",collect)
        self.assertIn("easu_timing.generation==easu_timing.policy.generation",collect)
        end=s.split("static void guest_staged_timing_end(VkCommandBuffer cb) {",1)[1].split("\n}",1)[0]
        self.assertIn("g_pass_draws!=1",end)
        self.assertIn("!easu_timing.drawn",end)
        ep=s.split("void vk_end_pass(void) {",1)[1].split("\n}",1)[0]
        self.assertLess(ep.index("vkCmdEndRendering("),ep.index("guest_staged_timing_end("))
        self.assertIn("guest_staged_timing_submit(accepted,fence);",s)
        self.assertIn("if (guest_staged_enabled()!=2) return 1;",s)
