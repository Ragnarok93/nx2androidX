"""Retired integrated GSR2 cost and external consumers join on one source."""
from pathlib import Path
import subprocess, tempfile, unittest
ROOT=Path(__file__).resolve().parents[1]
class GuestFlowCost(unittest.TestCase):
    def test_complete_cost_join_and_bounded_wait(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <stdio.h>
#ifdef GUEST_COST
#include "gfx_vk_guest_flow_cost.h"
#include "gfx_vk_source_budget.h"
static uint64_t replay_ticket;
static double total_ms;
static double replay(uint64_t t){return t==replay_ticket?total_ms:-1.;}
#endif
int main(void){
#ifndef GUEST_COST
    fprintf(stderr,"missing integrated temporal cost join\n");return 1;
#else
    dm_source_budget b={0};uint64_t epoch=0;
    dm_source_budget_begin(&b,10,123,16.666,1,3,1920,1080);
    assert(dm_source_budget_guest_fg(&b,10,2,1,55,50,1920,1080,1));
    assert(isnan(dm_source_budget_guest_external(&b,10,&epoch)));
    assert(!dm_source_budget_fg_complete(&b,55,50,1920,1080,2,4.));
    assert(dm_source_budget_fg_complete(&b,55,50,1920,1080,1,4.)==10);
    assert(isnan(dm_source_budget_guest_external(&b,10,&epoch)));
    assert(dm_source_budget_recon(&b,10,3,1920,1080,1.));
    assert(dm_source_budget_guest_external(&b,10,&epoch)==5.&&epoch==2);
    assert(!dm_source_budget_guest_fg(&b,10,2,0,0,0,0,0,0));
    dm_source_budget_begin(&b,11,123,16.666,0,0,1920,1080);
    assert(!dm_source_budget_guest_fg(&b,11,2,1,0,50,1920,1080,0));
    assert(isnan(dm_source_budget_guest_external(&b,11,&epoch)));
    assert(dm_source_budget_guest_fg(&b,11,2,0,0,0,0,0,0));
    assert(dm_source_budget_guest_external(&b,11,&epoch)==0.);
    dm_flow_feedback f=DM_FLOW_FEEDBACK_INIT;
    dm_flow_feedback_view v={0};
    dm_guest_flow_costs costs={0};
    dm_flow_budget p={.valid=1,.generation=3,.backoff=120};p.key.cadence_us=17000;
    dm_flow_feedback_publish(&f,10,2,16667,0);
    dm_guest_flow_cost_record(&costs,10,3,3.333f,4.);
    replay_ticket=10;total_ms=10.;
    dm_flow_feedback_read(&f,12,2,&v);
    assert(!dm_guest_flow_cost_observe(&costs,&p,&v,12,2,replay));assert(!p.last_sample);
    assert(!dm_flow_feedback_external(&f,10,4,5.));
    assert(dm_flow_feedback_external(&f,10,2,5.));
    assert(!dm_flow_feedback_external(&f,10,2,0.));
    dm_flow_feedback_read(&f,13,2,&v);
    // External work alone cannot justify a larger budget: display timing
    // can retire after the FG and reconstruction queries.
    assert(!dm_guest_flow_cost_observe(&costs,&p,&v,13,2,replay));assert(!p.last_sample);
    assert(dm_flow_feedback_display(&f,10,2,1.));
    dm_flow_feedback_read(&f,13,2,&v);
    // 16.667 - (10-4) - 5 - 1 = 4.667: 4ms temporal is affordable.
    assert(dm_guest_flow_cost_observe(&costs,&p,&v,13,2,replay)==1);
    assert(p.last_sample==10&&p.affordable==1&&!p.slow);
    assert(!dm_guest_flow_cost_observe(&costs,&p,&v,14,2,replay));
    // Missing consumers: wait, then keep nominal budget instead of zero cost.
    dm_guest_flow_cost_record(&costs,14,3,3.333f,4.);
    assert(!dm_guest_flow_cost_observe(&costs,&p,&v,21,2,replay));
    assert(dm_guest_flow_cost_observe(&costs,&p,&v,22,2,replay)==1&&p.slow==1);
    // Reject inconsistent totals (the integrated pass cannot exceed total).
    dm_flow_feedback_publish(&f,22,2,16667,0);assert(dm_flow_feedback_external(&f,22,2,0.));
    dm_guest_flow_cost_record(&costs,22,3,3.333f,4.);replay_ticket=22;total_ms=3.;
    dm_flow_feedback_read(&f,23,2,&v);assert(!dm_guest_flow_cost_observe(&costs,&p,&v,23,2,replay));
    assert(dm_guest_flow_cost_observe(&costs,&p,&v,30,2,replay)==1&&p.slow==2);
    dm_guest_flow_cost_record(&costs,30,3,3.333f,4.);++p.generation;
    assert(!dm_guest_flow_cost_observe(&costs,&p,&v,38,2,replay));assert(p.last_sample==22);
    // At expiry a missing display measurement may shrink, never enlarge,
    // the nominal allowance. A genuine complete join can still enlarge it.
    dm_flow_budget p2={.valid=1,.generation=7,.backoff=120};p2.key.cadence_us=17000;
    dm_guest_flow_costs partial={0};
    dm_flow_feedback_publish(&f,40,2,16667,0);
    assert(dm_flow_feedback_external(&f,40,2,0.));
    dm_guest_flow_cost_record(&partial,40,7,3.333f,4.);
    replay_ticket=40;total_ms=7.;
    dm_flow_feedback_read(&f,47,2,&v);
    assert(!dm_guest_flow_cost_observe(&partial,&p2,&v,47,2,replay));
    dm_flow_feedback_read(&f,48,2,&v);
    assert(dm_guest_flow_cost_observe(&partial,&p2,&v,48,2,replay)==1);
    assert(p2.last_sample==40&&p2.slow==1&&!p2.affordable);
    dm_flow_feedback_publish(&f,50,2,16667,0);
    assert(dm_flow_feedback_external(&f,50,2,5.));
    dm_guest_flow_cost_record(&partial,50,7,3.333f,2.);
    replay_ticket=50;total_ms=13.;
    dm_flow_feedback_read(&f,58,2,&v);
    assert(dm_guest_flow_cost_observe(&partial,&p2,&v,58,2,replay)==1);
    assert(p2.last_sample==50&&p2.slow==2&&!p2.affordable);
    dm_source_budget_clear(&b);assert(isnan(dm_source_budget_guest_external(&b,10,&epoch)));
#endif
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-lm','-o',str(exe)]
            if (android/'gfx_vk_guest_flow_cost.h').exists():cmd.append('-DGUEST_COST')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
