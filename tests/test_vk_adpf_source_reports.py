"""Delayed ADPF reports preserve source identity and fall back without a GPU wait."""
import subprocess,tempfile,unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
class AdpfSourceReports(unittest.TestCase):
    def test_ordered_matching_timeout_and_lifecycle(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <stdio.h>
#ifdef HAVE_REPORTS
#include "gfx_vk_adpf_source.h"
#endif
int main(void){
#ifndef HAVE_REPORTS
    fprintf(stderr,"no source-correlated ADPF report queue\n");return 1;
#else
    assert(dm_adpf_source_wall(1000000000,1024000000)==24000000);
    assert(!dm_adpf_source_wall(0,1024000000));
    assert(!dm_adpf_source_wall(1024000000,1000000000));
    dm_adpf_gpu_history h=DM_ADPF_GPU_INIT;
    dm_adpf_report_queue q={0};dm_adpf_report out;
    dm_adpf_report a={.ticket=10,.epoch=2,.target=16666667,.start=1000000000,.wall=12000000,.cpu=8000000,.cpu_complete=1};
    assert(dm_adpf_report_push(&q,a));assert(!dm_adpf_report_push(&q,a));
    a.ticket=11;a.start+=16666667;a.wall=10000000;a.cpu=6000000;
    assert(dm_adpf_report_push(&q,a));
    dm_adpf_gpu_publish(&h,11,2,9000000);
    assert(!dm_adpf_report_next(&q,&h,12,2,16666667,0,&out)); // don't reorder reports
    dm_adpf_gpu_publish(&h,10,4,1000000); // wrong epoch
    assert(!dm_adpf_report_next(&q,&h,13,2,16666667,0,&out));
    assert(!dm_adpf_report_next(&q,&h,14,2,16666667,0,&out));
    assert(dm_adpf_report_next(&q,&h,18,2,16666667,0,&out)&&out.ticket==10&&!out.gpu_known&&out.wall==12000000);
    assert(dm_adpf_report_next(&q,&h,18,2,16666667,0,&out)&&out.ticket==11&&out.gpu_known&&out.gpu==9000000&&out.cpu==6000000);
    assert(!dm_adpf_report_next(&q,&h,14,2,16666667,0,&out));
    a.ticket=15;a.epoch=2;assert(dm_adpf_report_push(&q,a));
    dm_adpf_gpu_publish(&h,15,2,0); // known zero is not missing
    assert(dm_adpf_report_next(&q,&h,16,2,16666667,0,&out)&&out.gpu_known&&!out.gpu);
    a.ticket=17;assert(dm_adpf_report_push(&q,a));
    dm_adpf_gpu_publish(&h,17,2,18000000);
    assert(dm_adpf_report_next(&q,&h,18,2,16666667,0,&out)&&out.gpu_known&&!dm_adpf_report_structured(&out)); // spans exceed wall
    a.ticket=19;assert(dm_adpf_report_push(&q,a));
    assert(!dm_adpf_report_next(&q,&h,20,4,16666667,0,&out)); // lifecycle changes discard
    a.ticket=20;a.epoch=4;assert(dm_adpf_report_push(&q,a));
    assert(!dm_adpf_report_next(&q,&h,21,4,33333333,0,&out)); // old target not reported against new session target
    a.ticket=22;a.target=33333333;assert(dm_adpf_report_push(&q,a));
    dm_adpf_gpu_publish(&h,22,4,7000000);dm_adpf_gpu_publish(&h,22,4,9000000);
    assert(dm_adpf_report_next(&q,&h,23,4,33333333,0,&out)&&out.gpu==7000000&&dm_adpf_report_structured(&out));
    a.ticket=24;assert(dm_adpf_report_push(&q,a));
    dm_adpf_gpu_publish(&h,24,4,1000000);dm_adpf_gpu_publish(&h,24+DM_ADPF_GPU_SLOTS,4,1000000);
    assert(dm_adpf_report_next(&q,&h,32,4,33333333,0,&out)&&!out.gpu_known);
    a.ticket=33;assert(dm_adpf_report_push(&q,a));
    assert(!dm_adpf_report_next(&q,&h,39,4,33333333,0,&out));
    dm_adpf_gpu_publish(&h,33,4,8000000);
    assert(dm_adpf_report_next(&q,&h,40,4,33333333,0,&out)&&dm_adpf_report_structured(&out));
    out.cpu_complete=0;
    assert(dm_adpf_report_structured(&out)&&dm_adpf_report_cpu_ns(&out)==0);
    // Obsolete membership must not wait eight source frames before newer
    // reports with already-completed GPU work can reach the hint session.
    a.ticket=41;a.thread_revision=1;assert(dm_adpf_report_push(&q,a));
    a.ticket=42;assert(dm_adpf_report_push(&q,a));
    a.ticket=43;a.thread_revision=2;assert(dm_adpf_report_push(&q,a));
    dm_adpf_gpu_publish(&h,43,4,7000000);
    assert(dm_adpf_report_next(&q,&h,43,4,33333333,2,&out)&&out.ticket==43&&out.gpu_known&&!q.count);
    // Current membership still preserves order and its bounded timeout.
    a.ticket=44;assert(dm_adpf_report_push(&q,a));
    a.ticket=45;assert(dm_adpf_report_push(&q,a));
    dm_adpf_gpu_publish(&h,45,4,7000000);
    assert(!dm_adpf_report_next(&q,&h,45,4,33333333,2,&out)&&q.count==2);
    assert(dm_adpf_report_next(&q,&h,52,4,33333333,2,&out)&&out.ticket==44&&!out.gpu_known);
    assert(dm_adpf_report_next(&q,&h,52,4,33333333,2,&out)&&out.ticket==45&&out.gpu_known&&!q.count);
    // Missing CPU measurements are not invented or replaced with a
    // partial thread maximum. Require a positive measured GPU component.
    dm_adpf_report partial={.start=1000000000,.wall=73000000,.cpu=13450000,.gpu=22610000,.gpu_known=1};
    assert(dm_adpf_report_structured(&partial)&&dm_adpf_report_cpu_ns(&partial)==0);
    partial.gpu=0;assert(!dm_adpf_report_structured(&partial));
    partial.gpu=80000000;assert(!dm_adpf_report_structured(&partial));
    partial.gpu=22610000;partial.gpu_known=0;assert(!dm_adpf_report_structured(&partial));
    partial.gpu_known=1;partial.cpu_complete=1;
    assert(dm_adpf_report_structured(&partial)&&dm_adpf_report_cpu_ns(&partial)==13450000);
    partial.cpu=-1;assert(!dm_adpf_report_structured(&partial));
    int32_t tids[]={111,222};int complete;
    assert(dm_adpf_participant_cpu(tids,1,111,3,111,2,120,&complete)==3&&complete);
    assert(dm_adpf_participant_cpu(tids,2,111,3,222,5,120,&complete)==5&&!complete);
    assert(dm_adpf_participant_cpu(tids,1,222,35,111,5,120,&complete)==5&&!complete);
    assert(dm_adpf_participant_cpu(tids,1,111,-1,111,-1,120,&complete)==-1&&!complete);
    assert(dm_adpf_participant_cpu(tids,1,222,10,333,5,120,&complete)==-1&&!complete);
#endif
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-I',str(android),str(p),'-o',str(exe)]
            if (android/'gfx_vk_adpf_source.h').exists():cmd.append('-DHAVE_REPORTS')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
