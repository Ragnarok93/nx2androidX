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

    def test_evidence_expiry(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_easu_policy.h"
static void pair(dm_easu_policy *p,uint64_t t,unsigned f,unsigned s){assert(dm_easu_policy_probe(p,t)==DM_EASU_FUSED);dm_easu_policy_observe(p,p->generation,t,DM_EASU_FUSED,f);assert(dm_easu_policy_probe(p,t+1)==DM_EASU_STAGED);dm_easu_policy_observe(p,p->generation,t+1,DM_EASU_STAGED,s);}
int main(void){dm_easu_policy p={0};dm_easu_policy_workload(&p,1);dm_easu_policy_observe(&p,p.generation,1,DM_EASU_FUSED,2000);assert(dm_easu_policy_probe(&p,61)==DM_EASU_STAGED);assert(dm_easu_policy_probe(&p,62)==DM_EASU_NONE);uint64_t gen=p.generation;dm_easu_policy_observe(&p,gen,62,DM_EASU_STAGED,1000);assert(!p.baseline&&!p.preferred&&p.retry_after==182&&p.generation!=gen);dm_easu_policy_workload(&p,2);pair(&p,100,2000,1200);assert(p.pairs==1);dm_easu_policy_advance(&p,162);assert(!p.pairs&&!p.wins&&p.retry_after==282);dm_easu_policy_workload(&p,3);for(unsigned i=0;i<4;i++)pair(&p,300+i*2,2000,1200);assert(p.preferred&&p.verified==307);dm_easu_policy_advance(&p,547);assert(p.preferred);gen=p.generation;dm_easu_policy_advance(&p,548);assert(!p.preferred&&!p.verified&&p.generation!=gen&&p.retry_after==668);dm_easu_policy_observe(&p,gen,549,DM_EASU_FUSED,2000);assert(!p.baseline);dm_easu_policy_workload(&p,4);for(unsigned i=0;i<4;i++)pair(&p,700+i*2,2000,1200);assert(p.preferred);pair(&p,827,2000,1200);assert(p.preferred&&p.pairs==1);dm_easu_policy_advance(&p,889);assert(!p.preferred&&!p.pairs);for(unsigned i=0;i<10000;i++){dm_easu_policy_workload(&p,100+i);uint64_t t=(uint64_t)i*1000+1;dm_easu_policy_observe(&p,p.generation,t,DM_EASU_FUSED,2000);dm_easu_policy_advance(&p,t+60);assert(p.baseline==2000);dm_easu_policy_advance(&p,t+61);assert(!p.baseline&&!p.preferred);assert(p.retry_after==t+181);}puts("10000 stale-baseline deadlines, partial votes, preference lease, stale generation PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(A),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_source_boundary_pressure(self):
        s=(A/"gfx_vk_exec.c").read_text()
        a=s.index("static void guest_staged_source_trim(void) {")
        body=s[a:s.index("\n}",a)+2]
        choose=s.split("static int guest_staged_choose(",1)[1].split("\n}",1)[0]
        self.assertLess(choose.index("dm_easu_policy_advance("),choose.index("guest_staged_timing_collect("))
        code=r'''
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include "gfx_vk_easu_policy.h"
static struct {dm_easu_policy policy;} easu_timing;
static struct {void *pass;int pending;} guest_easu;
static uint64_t g_tex_frame,completed;
static int mode=2,sharpness=50,critical,checks,trims,destroys,can_destroy;
enum {SP_FSR1=2};
static int dm_spatial_mode(void){return mode;}
static int dm_fsr_sharpness(void){return sharpness;}
static uint64_t vk_fence_done(void){return completed;}
typedef struct {int critical;} dm_fg_pressure_report;
static dm_fg_pressure_report vk_fg_pressure_snapshot(void){checks++;return (dm_fg_pressure_report){critical};}
static int dm_recon_pressure_critical(const dm_fg_pressure_report *p){return p->critical;}
static int vk_replay_easu_pass_destroy(void *pass,uint64_t done){assert(pass&&done==completed&&!guest_easu.pending);destroys++;return can_destroy;}
static unsigned vk_replay_easu_pass_trim(void *pass,uint64_t done){assert(pass&&done==completed&&!guest_easu.pending);trims++;return 1;}
''' + body + r'''
int main(void){guest_staged_source_trim();assert(!checks);dm_easu_policy *p=&easu_timing.policy;dm_easu_policy_workload(p,1);dm_easu_policy_observe(p,p->generation,1,DM_EASU_FUSED,2000);critical=1;g_tex_frame=1;guest_staged_source_trim();assert(!p->baseline&&p->retry_after==122&&checks==1&&!trims);guest_easu.pass=&guest_easu;guest_easu.pending=1;g_tex_frame=2;guest_staged_source_trim();assert(p->retry_after==123&&!trims);guest_easu.pending=0;g_tex_frame=3;guest_staged_source_trim();assert(trims==1&&p->retry_after==124);critical=0;g_tex_frame=124;dm_easu_policy_observe(p,p->generation,125,DM_EASU_FUSED,2000);assert(p->baseline==2000);g_tex_frame=185;guest_staged_source_trim();assert(!p->baseline&&p->retry_after==306);mode=0;guest_easu.pending=1;guest_staged_source_trim();assert(!p->valid&&!destroys);guest_easu.pending=0;guest_staged_source_trim();assert(destroys==1&&guest_easu.pass);can_destroy=1;guest_staged_source_trim();assert(destroys==2&&!guest_easu.pass);int n=checks;guest_staged_source_trim();assert(checks==n);puts("source boundary pressure before allocation, pending ownership, expiry and retirement PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(A),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
