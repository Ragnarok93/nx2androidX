"""Retired GPU work may justify downward relief despite rejected generated outputs."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]

class FGDeliveryRelief(unittest.TestCase):
    def test_measured_relief_without_recovery_credit(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_fg_governor.h"
static dm_fg_timing s;
static dm_fg_flow_request sample(dm_fg_governor *g,double budget,int delivered,int recover,int complete){
    s.serial++;return dm_fg_governor_observe_delivery(g,&s,budget,.1,delivered,recover,complete);
}
static void reset(dm_fg_governor *g){dm_fg_governor_reset(g,50,1);s=(dm_fg_timing){.epoch=1,.scale=50,.generated=2,.valid=1,.copy_ms=1,.shared_ms=3,.refine_ms=4,.output_ms=1,.total_ms=9};}
int main(void){
    dm_fg_governor g;reset(&g);
    for(int i=0;i<3;i++)assert(sample(&g,5,0,1,1).reason==FG_FLOW_HOLD);
    dm_fg_flow_request r=sample(&g,5,1,1,1);assert(r.reason==FG_FLOW_DOWN&&r.pct==40);
    reset(&g);for(int i=0;i<80;i++)assert(sample(&g,20,1,1,1).reason==FG_FLOW_HOLD);assert(g.up==0);
    reset(&g);for(int i=0;i<80;i++)assert(sample(&g,5,-1,1,1).reason==FG_FLOW_HOLD);assert(g.down==0);
    reset(&g);g.probe=1;g.baseline=9;g.base_budget=9;g.probe_count=2;g.prior=60;assert(sample(&g,9,1,1,1).reason==FG_FLOW_HOLD&&!g.probe);
    reset(&g);for(int i=0;i<39;i++)assert(sample(&g,20,2,1,1).reason==FG_FLOW_HOLD);assert(g.up>3.8);assert(sample(&g,20,1,1,1).reason==FG_FLOW_HOLD&&g.up==0);
    for(int i=0;i<39;i++)assert(sample(&g,20,2,1,1).reason==FG_FLOW_HOLD);
    assert(sample(&g,20,2,1,1).reason==FG_FLOW_UP);
    reset(&g);s.transition=1;for(int i=0;i<8;i++)assert(sample(&g,5,0,1,1).reason==FG_FLOW_HOLD);assert(g.down==0);
    reset(&g);s.valid=0;for(int i=0;i<8;i++)assert(sample(&g,5,0,1,1).reason==FG_FLOW_HOLD);assert(g.down==0);
    reset(&g);for(int i=0;i<8;i++)assert(sample(&g,NAN,0,1,1).reason==FG_FLOW_HOLD);assert(g.down==0);
    reset(&g);for(int i=0;i<3;i++)assert(sample(&g,5,0,1,0).reason==FG_FLOW_HOLD);
    assert(sample(&g,5,0,1,0).reason==FG_FLOW_DOWN);
    // Duplicate, stale and mismatched samples never accumulate relief.
    reset(&g);assert(sample(&g,5,0,1,1).reason==FG_FLOW_HOLD);
    for(int i=0;i<50;i++)assert(dm_fg_governor_observe_delivery(&g,&s,5,.1,0,1,1).reason==FG_FLOW_HOLD);
    s.epoch=2;for(int i=0;i<8;i++)assert(sample(&g,5,0,1,1).reason==FG_FLOW_HOLD);
    assert(g.down<.2);
    s.epoch=1;s.scale=60;for(int i=0;i<8;i++)assert(sample(&g,5,0,1,1).reason==FG_FLOW_HOLD);assert(g.down==0);
    puts("measured relief only; accepted recovery preserved");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(ROOT/'nxnative/dm/android'),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
