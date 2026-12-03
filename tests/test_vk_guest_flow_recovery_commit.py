"""Replay GSR2 cooldown is consumed by accepted temporal work, not recording."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/'nxnative/dm/android'

class GuestFlowRecoveryCommit(unittest.TestCase):
    def test_read_only_admission_and_accepted_commit(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_flow_budget.h"
int main(void) {
    dm_flow_budget p={0};
    dm_flow_workload w={.iw=1280,.ih=720,.ow=1920,.oh=1080,.cadence_us=17000};
    dm_flow_budget_set_workload(&p,&w);
    dm_flow_budget_overload(&p,10);
    for(uint64_t t=11;t<=130;t++)dm_flow_budget_pressure(&p,t,0);
    uint64_t generation=p.generation,retry=p.retry_after;
    assert(dm_flow_budget_can_attempt(&p,130));
    assert(dm_flow_budget_can_attempt(&p,130)); // failed record/submit does not consume
    assert(p.generation==generation && p.retry_after==retry && p.recovery_quiet==30);
    dm_flow_budget_pressure(&p,131,1);
    assert(!dm_flow_budget_can_attempt(&p,131));
    for(uint64_t t=132;t<=161;t++)dm_flow_budget_pressure(&p,t,0);
    assert(dm_flow_budget_can_attempt(&p,161));
    assert(dm_flow_budget_allow(&p,161)); // accepted submission
    assert(!p.retry_after&&p.generation==generation+1&&!p.recovery_quiet);
    assert(dm_flow_budget_can_attempt(&p,162));
    assert(dm_flow_budget_allow(&p,162)&&p.generation==generation+1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_replay_production_commit(self):
        s=(A/'gfx_vk_exec.c').read_text()
        record=s.split('static VkDescriptorSet guest_flow_record(',1)[1].split('static int prepare_draw(',1)[0]
        self.assertIn('dm_flow_budget_can_attempt(&guest_flow.policy,decision)',record)
        self.assertNotIn('dm_flow_budget_allow(',record)
        self.assertIn('guest_flow.pending_budget_ticket=decision;',record)
        submit=s.split('void vk_guest_flow_submitted(',1)[1].split('static unsigned guest_flow_slot(',1)[0]
        self.assertIn('int commit = accepted && guest_flow.drawn;',submit)
        self.assertLess(submit.index('if (commit) {'),submit.index('dm_flow_budget_allow('))
        self.assertIn('guest_flow.slots[guest_flow.slot].generation=guest_flow.policy.generation;',submit)
        self.assertIn('guest_flow.pending_budget_ticket=0;',submit)
