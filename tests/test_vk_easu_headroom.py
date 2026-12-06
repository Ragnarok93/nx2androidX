"""Automatic staged FSR requires current, matched aggregate headroom."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class EasuHeadroom(unittest.TestCase):
    def test_budget_gate(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_easu_headroom.h"
int main(void){assert(dm_easu_headroom_gate(1,0,0,16667,8,1,2,1,2)==DM_EASU_BUDGET_READY);assert(dm_easu_headroom_gate(1,0,0,16667,13,1,2,1,2)==DM_EASU_BUDGET_STRESSED);assert(dm_easu_headroom_gate(1,2,0,16667,8,1,2,1,2)==DM_EASU_BUDGET_STRESSED);assert(dm_easu_headroom_gate(1,0,1,16667,8,1,2,1,2)==DM_EASU_BUDGET_STRESSED);assert(dm_easu_headroom_gate(1,0,0,16667,8,1,2,0,0)==DM_EASU_BUDGET_UNKNOWN);assert(dm_easu_headroom_gate(0,5,0,16667,8,1,2,1,2)==DM_EASU_BUDGET_UNKNOWN);assert(dm_easu_headroom_gate(1,0,0,16667,NAN,1,2,1,2)==DM_EASU_BUDGET_UNKNOWN);assert(dm_easu_headroom_gate(1,0,0,16667,8,1,INFINITY,1,2)==DM_EASU_BUDGET_UNKNOWN);assert(dm_easu_headroom_gate(1,0,0,16667,8,1,2,1,-1)==DM_EASU_BUDGET_UNKNOWN);for(unsigned i=0;i<100000;i++){unsigned cadence=10000+i%30001;double replay=(i%24000)/1000.0,external=(i%5000)/1000.0,display=(i%4000)/1000.0;int expected=replay+external+display<=(double)cadence*0.00085?DM_EASU_BUDGET_READY:DM_EASU_BUDGET_STRESSED;assert(dm_easu_headroom_gate(1,1,0,cadence,replay,1,external,1,display)==expected);}puts("100000 headroom cases and missing/thermal/overload checks PASS");}
'''
        self.compile_run(code)

    def compile_run(self,code):
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-pthread","-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(A),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_replay_join(self):
        source=(A/"gfx_vk_exec.c").read_text()
        start=source.index("static int guest_staged_headroom(")
        body=source[start:source.index("\n}",start)+2]
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_easu_headroom.h"
#include "gfx_vk_fg_pressure.h"
#include "gfx_vk_flow_feedback.h"
static dm_flow_feedback guest_flow_feedback=DM_FLOW_FEEDBACK_INIT;
static uint64_t now=10,lookup;
static double gpu=8;
static uint64_t vk_replay_current_source(void){return now;}
static double vk_replay_source_ms(uint64_t ticket){lookup=ticket;return gpu;}
''' + body + r'''
static void row(uint64_t t,uint64_t e,uint32_t cadence,int stressed,int full){dm_flow_feedback_publish(&guest_flow_feedback,t,e,cadence,stressed);if(full){assert(dm_flow_feedback_external(&guest_flow_feedback,t,e,2));assert(dm_flow_feedback_display(&guest_flow_feedback,t,e,2));}}
int main(void){dm_fg_pressure_report p={.fresh=1,.thermal=0};uint32_t cadence;assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_UNKNOWN);row(7,2,16667,0,1);row(8,2,16700,0,0);assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_READY&&lookup==7&&cadence==16700);gpu=13;assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_STRESSED);gpu=-1;assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_UNKNOWN);gpu=8;assert(guest_staged_headroom(&p,4,&cadence)==DM_EASU_BUDGET_UNKNOWN);row(9,2,25000,0,0);assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_UNKNOWN);assert(dm_flow_feedback_external(&guest_flow_feedback,9,2,2));assert(dm_flow_feedback_display(&guest_flow_feedback,9,2,2));assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_READY&&lookup==9);row(10,2,25000,1,0);now=11;assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_STRESSED);now=20;assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_UNKNOWN);p.thermal=2;assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_STRESSED);p.fresh=0;assert(guest_staged_headroom(&p,2,&cadence)==DM_EASU_BUDGET_UNKNOWN);puts("source-matched costs, cadence transition, lifecycle, stale and thermal veto PASS");}
'''
        self.compile_run(code)
        choose=source.split("static int guest_staged_choose(",1)[1].split("\n}",1)[0]
        self.assertLess(choose.index("if (guest_staged_enabled()!=2) return 1;"),choose.index("guest_staged_headroom("))
        self.assertLess(choose.index("if (budget!=DM_EASU_BUDGET_READY)"),choose.index("vkCmdResetQueryPool("))
        self.assertIn("(cadence+500u)/1000u",choose)
        self.assertIn("easu_timing.fence<=vk_fence_done()",choose)
