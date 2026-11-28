"""Delayed source feedback must not manufacture or lose recovery evidence."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
class GuestFlowFeedback(unittest.TestCase):
    def test_delayed_batched_full_width_tickets_and_lifecycle(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <stdio.h>
#ifdef FLOW_FEEDBACK
#include "gfx_vk_flow_feedback.h"
#endif
int main(void){
#ifndef FLOW_FEEDBACK
    fprintf(stderr,"missing source-ticket feedback ring\n");return 1;
#else
    const uint64_t base=UINT64_C(1)<<32;
    dm_flow_feedback f=DM_FLOW_FEEDBACK_INIT;
    dm_flow_feedback_view v={0};
    dm_flow_budget p={.valid=1,.backoff=120,.retry_after=base+1,.generation=1};
    p.key.cadence_us=17000;
    for(uint64_t i=1;i<=30;i+=2){
        dm_flow_feedback_publish(&f,base+i,2,16667,0);
        dm_flow_feedback_publish(&f,base+i+1,2,16667,0);
        uint64_t now=base+i+3;
        assert(dm_flow_feedback_read(&f,now,2,&v));
        uint64_t evidence=dm_flow_feedback_apply(&p,&v,now,2,base+1,0);
        assert(evidence==base+i+1 && p.recovery_quiet==i+1);
        // Reusing the same delayed sample must not add or remove credit.
        assert(dm_flow_feedback_apply(&p,&v,now+1,2,base+1,0)==evidence);
        assert(p.recovery_quiet==i+1);
    }
    assert(dm_flow_budget_recovery_due(&p,base+30));
    // Old epoch, stale observations and local pressure cannot release cooldown.
    assert(!dm_flow_feedback_apply(&p,&v,base+39,2,base+1,0));
    assert(!p.recovery_quiet);
    assert(!dm_flow_feedback_apply(&p,&v,base+32,4,base+1,0));
    dm_flow_feedback_publish(&f,base+31,4,16667,0);
    assert(dm_flow_feedback_read(&f,base+32,4,&v));
    assert(!dm_flow_feedback_apply(&p,&v,base+32,4,base+31,1));
    assert(p.last_pressure==base+32 && !p.recovery_quiet);
    // A missing source cannot be counted, even if a newer one is quiet.
    dm_flow_feedback_publish(&f,base+34,4,16667,0);
    assert(dm_flow_feedback_read(&f,base+35,4,&v));
    assert(dm_flow_feedback_apply(&p,&v,base+35,4,base+31,0)==base+34);
    assert(p.recovery_quiet==1);
    // Earlier publication cannot replace the newest evidence.
    dm_flow_feedback_publish(&f,base+33,4,16667,0);
    assert(dm_flow_feedback_read(&f,base+35,4,&v));assert(v.count==2);
    assert(!pthread_mutex_lock(&f.mu));assert(!dm_flow_feedback_read(&f,base+35,4,&v));
    assert(!pthread_mutex_unlock(&f.mu));assert(v.count==2);
    // A cadence change or new geometry must not consume earlier samples.
    assert(!dm_flow_feedback_apply(&p,&v,base+35,4,base+35,0));
    p.key.cadence_us=33000;
    assert(!dm_flow_feedback_apply(&p,&v,base+35,4,base+31,0));
    // An overload from delayed observations is dated at the decision, not backdated.
    p=(dm_flow_budget){.valid=1,.backoff=120,.generation=1};p.key.cadence_us=17000;
    for(uint64_t i=40;i<=43;i++)dm_flow_feedback_publish(&f,base+i,4,16667,1);
    assert(dm_flow_feedback_read(&f,base+45,4,&v));
    assert(!dm_flow_feedback_apply(&p,&v,base+45,4,base+40,0));
    assert(p.retry_after==base+165 && p.last_pressure==base+45);
#endif
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-o',str(exe)]
            if (android/'gfx_vk_flow_feedback.h').exists():cmd.append('-DFLOW_FEEDBACK')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
