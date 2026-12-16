"""Run the actual desired-presentation-time scheduler with a deterministic clock."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class PaceDependencies(unittest.TestCase):
    def test_completed_dependencies_and_future_horizon(self):
        android = ROOT / 'nxnative/dm/android'
        src = (android / 'gfx_vk_present.c').read_text()
        start = src.index('static uint64_t pace_desired(')
        body = src[start:src.index('\n}', start)+2]
        first = src.index('static int present_one(')
        present = src[first:src.index('\n}', first)]
        self.assertTrue('vk_fence_done() < mtl_last_fence()' not in present,
                        'a global replay advance invalidates the already retired source')
        code = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "gfx_vk_pace_policy.h"
#define VKLOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
static struct {int has_dtiming;} V={1};
static int g_swap=1,g_pace_on=1;
static uint64_t g_refresh_ns=8333333,g_pace_anchor=1000000000,g_pace_target,g_pace_ideal;
static uint64_t g_pace_n,g_pace_resync,g_pace_slip,g_pace_horizon,g_pace_ready;
static uint32_t g_pace_id,g_pace_anchor_id;
static uint64_t now=1000000000;
static uint64_t mono_ns(void){return now;}
static int vk_pass_dump_user_active(void){return 0;}
static uint64_t pace_snap(uint64_t t){return vk_pace_snap(t,g_refresh_ns,g_pace_anchor);}
''' + body + r'''
static vk_pace_decision decision;
static uint64_t step(double period,int ready){
    // Simulate fresh compositor feedback on the existing grid.
    g_pace_anchor=now-(now-g_pace_anchor)%g_refresh_ns;
    g_pace_anchor_id=g_pace_id++;
    return pace_desired(period,ready?0:12000000,VK_PACE_COMPOSE_PROVISIONAL_NS,&decision);
}
int main(void){
    uint64_t refresh = g_refresh_ns;
    vk_pace_cost_history history = {0};
    const vk_pace_cost_key copy = {{1920,1080}}, overlay = {{1920,1080,1}};
    int measured;
    assert(vk_pace_compose_ns(&history,&copy,2,refresh,&measured)==3000000 && !measured);
    vk_pace_cost_record(&history,overlay,1,7000000);
    vk_pace_cost_record(&history,copy,2,800000);
    vk_pace_cost_record(&history,copy,3,900000);
    assert(vk_pace_compose_ns(&history,&copy,4,refresh,&measured)==900000 && measured);
    assert(vk_pace_compose_ns(&history,&overlay,4,refresh,&measured)==7000000 && measured);
    assert(vk_pace_compose_ns(&history,&copy,100,refresh,&measured)==3000000 && !measured);
    vk_pace_cost_record(&history,copy,100,50000000);
    assert(vk_pace_compose_ns(&history,&copy,101,refresh,&measured)==refresh && measured);
    assert(vk_pace_compose_ns(&history,&copy,100,refresh,&measured)==3000000 && !measured);
    // The target source ended at serial 10. Later unrelated serial 11
    // cannot make its completed work outstanding.
    assert(vk_pace_dependency_ns(refresh,10,10,1,1,12000000,0,0,0)==0);
    assert(vk_pace_dependency_ns(refresh,9,10,1,2,12000000,0,0,0)==6000000);
    assert(vk_pace_dependency_ns(refresh,9,10,1,2,12000000,1,0,0)==0);
    assert(vk_pace_dependency_ns(refresh,10,10,0,2,12000000,0,1,1)==2*(refresh/4));
    assert(vk_pace_dependency_ns(refresh,10,0,0,0,0,0,0,0)==refresh/2);
    assert(vk_pace_dependency_ns(refresh,9,10,1,1,UINT64_MAX,0,1,1)<=3*refresh);
    (void)g_pace_ready;(void)g_pace_horizon;(void)pace_snap;
    uint64_t pending=step(1./120.,0);
    g_pace_target=g_pace_ideal=0;
    uint64_t ready=step(1./120.,1);
    if(!ready || ready>=pending){fprintf(stderr,"retired dependencies still charged full scene: %llu >= %llu\n",(unsigned long long)ready,(unsigned long long)pending);return 1;}
    assert(pending-ready>=g_refresh_ns);
    g_pace_target=g_pace_ideal=now+500000000;
    assert(step(1./120.,1)==0&&!g_pace_target&&!g_pace_ideal);
    assert(g_pace_horizon==1 && decision.action==VK_PACE_HORIZON_REBASE);
    assert(decision.grid_ns > decision.earliest_ns);
    assert(step(1./120.,1)>now);
    // Normal 120 Hz cadence with steady CPU clock and completed dependencies.
    uint64_t prev=g_pace_target;
    for(unsigned i=0;i<200;i++){
        now+=g_refresh_ns;
        assert(step(1./120.,1)>now);
        assert(g_pace_target-prev==g_refresh_ns);
        prev=g_pace_target;
    }
    // A missed refresh rebases; a disabled/unlocked schedule clears its phase.
    now+=200000000;
    assert(step(1./120.,1)>now&&g_pace_resync==1);
    assert(decision.action==VK_PACE_DEADLINE_REBASE && decision.grid_ns < decision.earliest_ns);
    assert(!step(0,1)&&!g_pace_target&&!g_pace_ideal&&decision.action==VK_PACE_UNTIMED);
    // S25 FE source 3167: estimated readiness missed by 59,997 ns.
    // A full extra vsync was previously reserved despite ample margin.
    g_refresh_ns=16670649;
    g_pace_anchor=now;
    now+=59997;
    g_pace_target=g_pace_ideal=g_pace_anchor+g_refresh_ns;
    g_pace_anchor_id=g_pace_id++;
    assert(pace_desired(1./60.,g_refresh_ns-1900000,1900000,&decision)>now);
    assert(decision.action==VK_PACE_GRID&&decision.earliest_ns-decision.grid_ns==59997);
    assert(g_pace_target==g_pace_anchor+2*g_refresh_ns);
    now+=g_refresh_ns+5000000;
    g_pace_anchor_id=g_pace_id++;
    assert(pace_desired(1./60.,g_refresh_ns-1900000,1900000,&decision)>now);
    assert(decision.action==VK_PACE_DEADLINE_REBASE);
    // Preserve fractional 40 fps scheduling on 60 Hz when the source arrives on time.
    g_refresh_ns=16666667;g_pace_anchor=now;g_pace_target=g_pace_ideal=0;
    uint64_t initial=step(1./40.,1);assert(initial>now);
    prev=g_pace_target;
    for(unsigned i=0;i<40;i++){
        now+=25000000;
        assert(step(1./40.,1)>now);
        assert(g_pace_target-prev==g_refresh_ns||g_pace_target-prev==2*g_refresh_ns);
        prev=g_pace_target;
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            c=Path(d)/'pace.c';c.write_text(code);exe=c.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(android),str(c),'-lm','-o',str(exe)]
            subprocess.run(cmd,check=True)
            run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)
