"""Join GPU stages by source ticket; no cross-frame estimates or double charging."""
import subprocess,tempfile,unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
class SourceBudget(unittest.TestCase):
    def test_ticket_join_and_unknown_cost(self):
        android=ROOT/'nxnative/dm/android'
        modern=(android/'gfx_vk_source_budget.h').exists()
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#ifdef SOURCE_BUDGET
#include "gfx_vk_source_budget.h"
#endif
int main(void){
#ifndef SOURCE_BUDGET
    fprintf(stderr,"no source-keyed residual budget\n");return 1;
#else
    dm_source_budget b={0};
    dm_source_budget_begin(&b,10,123,16.666,1,4,1920,1080);
    assert(isnan(dm_source_budget_residual(&b,10,123,10.)));
    assert(!dm_source_budget_recon(&b,9,4,1920,1080,2.));
    assert(!dm_source_budget_recon(&b,10,3,1920,1080,2.));
    assert(!dm_source_budget_recon(&b,10,4,1280,720,2.));
    assert(!dm_source_budget_recon(&b,10,4,1920,1080,NAN));
    assert(dm_source_budget_recon(&b,10,4,1920,1080,2.));
    assert(fabs(dm_source_budget_residual(&b,10,123,10.)-3.666)<1e-6);
    int complete=1;
    assert(fabs(dm_source_budget_observed(&b,10,123,10.,&complete)-4.666)<1e-6&&!complete);
    assert(isnan(dm_source_budget_observed(&b,10,321,10.,&complete))&&!complete);
    assert(dm_source_budget_display(&b,10,2.5));
    assert(fabs(dm_source_budget_observed(&b,10,123,10.,&complete)-2.166)<1e-6&&complete);
    assert(!dm_source_budget_display(&b,10,1.));
    assert(isnan(dm_source_budget_observed(&b,10,123,NAN,&complete))&&!complete);
    assert(isnan(dm_source_budget_residual(&b,10,123,-1.)));
    assert(isnan(dm_source_budget_residual(&b,10,321,10.)));
    assert(!dm_source_budget_recon(&b,10,4,1920,1080,10.));
    // Replay includes any replay-integrated GSR2. No separate charge if
    // no presentation reconstruction was submitted.
    dm_source_budget_begin(&b,11,456,16.666,0,0,1920,1080);
    assert(fabs(dm_source_budget_residual(&b,11,456,12.)-3.666)<1e-6);
    assert(dm_source_budget_residual(&b,11,456,18.)<0.);
    dm_source_budget_clear(&b);
    assert(isnan(dm_source_budget_residual(&b,10,123,10.)));
    assert(!dm_source_budget_recon(&b,10,4,1920,1080,2.));
    dm_source_budget_begin(&b,12,123,16.666,1,4,1920,1080);
    dm_source_budget_begin(&b,12+DM_SOURCE_BUDGET_SLOTS,123,16.666,1,4,1920,1080);
    assert(!dm_source_budget_recon(&b,12,4,1920,1080,2.));
    assert(isnan(dm_source_budget_residual(&b,12,123,10.)));
#endif
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'budget.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(android),str(p),'-lm','-o',str(exe)]
            if modern:cmd.append('-DSOURCE_BUDGET')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)

    def test_actual_submission_extent_not_requested_target(self):
        android=ROOT/'nxnative/dm/android'
        source=(android/'gfx_vk_present.c').read_text()
        start=source.index('    dm_source_budget_begin(&g_source_budget,ticket,')
        block=source[start:source.index(';',start)+1]
        code=r'''
#include <assert.h>
#include "gfx_vk_source_budget.h"
static dm_source_budget g_source_budget;
typedef struct {struct {unsigned w,h;} texture;} spatial_image;
static void begin(uint64_t ticket, unsigned spatial_active, spatial_image *reconstructed) {
    struct {unsigned width,height;} target={1920,1080};
    struct {unsigned period_us;} cadence={16667};
    uint64_t fg_workload=42;
'''+block+r'''
}
int main(void){
    spatial_image rc={{1280,720}}, scaled={{2560,1440}};
    begin(1,0,&rc);
    assert(!dm_source_budget_recon(&g_source_budget,1,0,1920,1080,.7));
    assert(dm_source_budget_recon(&g_source_budget,1,0,1280,720,.7));
    assert(g_source_budget.rows[1].recon_known&&g_source_budget.rows[1].recon_ms==.7);
    assert(dm_source_budget_display(&g_source_budget,1,1.2));
    assert(dm_source_budget_track_fg(&g_source_budget,1,2,0,0,0,0,0,0,0));
    uint64_t epoch=0;
    assert(fabs(dm_source_budget_full_gpu(&g_source_budget,1,10.,&epoch)-11.9)<1e-6&&epoch==2);
    begin(2,4,&scaled);
    assert(dm_source_budget_recon(&g_source_budget,2,4,2560,1440,2.5));
    begin(3,0,NULL);assert(g_source_budget.rows[3].recon_known&&!g_source_budget.rows[3].separate_recon);
    assert(!dm_source_budget_recon(&g_source_budget,3,0,1920,1080,1));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'budget.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(android),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
