"""Source pressure vetoes upward recovery without erasing measured downward dwell."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/'nxnative/dm/android'

class FGPressureRelief(unittest.TestCase):
    def test_continuous_pressure_does_not_starve_relief(self):
        src=(A/'dm_framegen.c').read_text()
        start=src.index('void dm_fg_prepare_workload(uint64_t key,uint64_t ns,int blocked) {',
                        src.index('static void fg_timing_invalidate'))
        body=src[start:src.index('\n}',start)+2]
        code=r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include "gfx_vk_fg_governor.h"
#include "gfx_vk_fg_coordination.h"
enum {LSFG_GRAPH_EMPTY,LSFG_GRAPH_BUILDING,LSFG_GRAPH_WARMING};
static struct {uint64_t source_ns,coordination_ns;dm_fg_coordination coordination;dm_fg_governor shadow;struct {int running;} upward_measure;struct {unsigned phase,scale;} graph;int flow;} F;
static atomic_int g_retirement_failed;
static unsigned cancels,invalidates,leases;
static int live=1;
static int fg_live_enabled(void){return live;}
static void vk_quality_recovery_fg_cancel(void){leases++;}
static void fg_cancel_request(void){cancels++;dm_fg_governor_gap(&F.shadow);F.shadow.probe=0;F.upward_measure.running=0;F.graph.phase=0;}
static void fg_timing_invalidate(void){invalidates++;fg_cancel_request();}
''' + body + r'''
int main(void){
 F.flow=50;dm_fg_prepare_workload(1,100000000,0);assert(invalidates==1);
 F.shadow.down=.1;F.shadow.up=2;F.shadow.probe=1;F.shadow.probe_time=.1;F.shadow.probe_sum=1;
 for(unsigned i=2;i<=4;i++){
   dm_fg_prepare_workload(1,(uint64_t)i*100000000,1);
   assert(F.shadow.down>0 && F.shadow.up==0 && !F.shadow.probe && F.shadow.probe_time==0 && F.shadow.probe_sum==0);
   F.shadow.down+=.1;
 }
 assert(F.shadow.down>=.399 && !dm_fg_coordination_recover(&F.coordination,F.source_ns));
 F.graph.phase=LSFG_GRAPH_BUILDING;F.graph.scale=40;unsigned before=cancels;
 dm_fg_prepare_workload(1,500000000,1);assert(cancels==before&&F.graph.phase==LSFG_GRAPH_BUILDING);
 F.graph.scale=60;dm_fg_prepare_workload(1,600000000,1);assert(cancels==before+1&&F.graph.phase==0);
 F.shadow.down=.2;dm_fg_prepare_workload(2,700000000,1);assert(invalidates==2&&F.shadow.down==0);
 F.upward_measure.running=1;before=cancels;dm_fg_prepare_workload(2,800000000,1);assert(cancels==before+1);
 dm_fg_prepare_workload(2,900000000,0);assert(!dm_fg_coordination_recover(&F.coordination,4899999999ULL));assert(dm_fg_coordination_recover(&F.coordination,4900000000ULL));
 // Exercise the real governor, interleaving fresh matched samples with
 // the production preparation path at each stressed source.
 dm_fg_governor_reset(&F.shadow,50,1);
 dm_fg_timing sample={.epoch=1,.scale=50,.generated=1,.valid=1,.copy_ms=1,.shared_ms=3,.refine_ms=4,.output_ms=1,.total_ms=9};
 for(unsigned i=1;i<=4;i++){
     dm_fg_prepare_workload(2,5000000000ULL+i*100000000ULL,1);
     sample.serial=i;
     dm_fg_flow_request q=dm_fg_governor_observe_delivery(&F.shadow,&sample,5,.1,0,0,1);
     assert(q.reason==(i==4?FG_FLOW_DOWN:FG_FLOW_HOLD));
     if(i==4)assert(q.pct==40);
 }
 live=0;before=cancels;dm_fg_prepare_workload(3,6000000000ULL,1);assert(cancels==before&&F.source_ns==6000000000ULL);
 puts("continuous stress retains downward evidence; upward probes canceled; workload resets preserved");
 return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(A),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
