"""Complete GPU costs include each source's replay, reconstruction, FG and output."""
import subprocess, tempfile, unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
class AdpfGpuJoin(unittest.TestCase):
    def test_complete_source_cost_and_nonintegrated_fg(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_source_budget.h"
int main(void){
#ifndef FULL_GPU
    fprintf(stderr,"no complete source GPU join for ordinary presents\n");return 1;
#else
    dm_source_budget b={0};uint64_t epoch=99;
    dm_source_budget_begin(&b,20,123,16.666,1,4,1920,1080);
    assert(dm_source_budget_track_fg(&b,20,2,0,1,88,50,1920,1080,1));
    assert(isnan(dm_source_budget_full_gpu(&b,20,7.,&epoch)));
    assert(!dm_source_budget_fg_complete(&b,89,50,1920,1080,1,4.));
    assert(dm_source_budget_fg_complete(&b,88,50,1920,1080,1,4.)==20);
    assert(dm_source_budget_recon(&b,20,4,1920,1080,2.));
    assert(isnan(dm_source_budget_full_gpu(&b,20,7.,&epoch))); // no estimated display
    assert(dm_source_budget_display(&b,20,1.));
    assert(dm_source_budget_full_gpu(&b,20,7.,&epoch)==14.&&epoch==2);
    assert(isnan(dm_source_budget_guest_external(&b,20,&epoch))); // not guest temporal
    assert(isnan(dm_source_budget_full_gpu(&b,20,-1.,&epoch)));
    assert(isnan(dm_source_budget_full_gpu(&b,20,NAN,&epoch)));
    dm_source_budget_begin(&b,21,123,16.666,0,0,1920,1080);
    assert(dm_source_budget_guest_fg(&b,21,2,0,0,0,0,0,0));
    assert(dm_source_budget_display(&b,21,1.));
    assert(dm_source_budget_full_gpu(&b,21,8.,&epoch)==9.); // integrated pass included once
    assert(dm_source_budget_guest_external(&b,21,&epoch)==0.);
    dm_source_budget_begin(&b,22,123,16.666,0,0,1920,1080);
    assert(!dm_source_budget_track_fg(&b,22,2,0,1,0,50,1920,1080,0));
    assert(dm_source_budget_display(&b,22,1.));
    assert(isnan(dm_source_budget_full_gpu(&b,22,8.,&epoch)));
    dm_source_budget_begin(&b,20+DM_SOURCE_BUDGET_SLOTS,123,16.666,0,0,1920,1080);
    assert(isnan(dm_source_budget_full_gpu(&b,20,7.,&epoch)));
    dm_source_budget_clear(&b);assert(isnan(dm_source_budget_full_gpu(&b,21,8.,&epoch)));
    // Warmup and rejected generated output still consumed GPU time.
    dm_source_budget_begin(&b,31,1,16.666,0,0,1920,1080);
    dm_source_budget_begin(&b,32,2,16.666,0,0,1920,1080);
    assert(dm_source_budget_track_fg(&b,31,4,1,1,111,50,1920,1080,0));
    assert(dm_source_budget_track_fg(&b,32,4,0,1,112,25,1920,1080,2));
    assert(!dm_source_budget_fg_complete(&b,111,50,1920,1080,2,1.25));
    assert(dm_source_budget_fg_complete(&b,112,25,1920,1080,2,5.0)==32);
    assert(dm_source_budget_fg_complete(&b,111,50,1920,1080,0,1.25)==31);
    assert(dm_source_budget_guest_external(&b,31,&epoch)==1.25&&epoch==4);
    assert(dm_source_budget_display(&b,32,0.5));
    assert(dm_source_budget_full_gpu(&b,32,7.0,&epoch)==12.5&&epoch==4);
#endif
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(android),str(p),'-lm','-o',str(exe)]
            if 'dm_source_budget_full_gpu(' in (android/'gfx_vk_source_budget.h').read_text():cmd.append('-DFULL_GPU')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
