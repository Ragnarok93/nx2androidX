"""Exercise source cadence, WSI suppression and execution joins on one clock."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class SourcePipelineTrace(unittest.TestCase):
    def test_fixed_cadence_recovers_across_service_and_refresh_changes(self):
        android = ROOT / 'nxnative/dm/android'
        code = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "gfx_vk_fg_cadence.h"
#include "gfx_vk_pace_policy.h"
#include "gfx_vk_present_admission.h"
#include "gfx_vk_source_budget.h"
#include "lsfg/lsfg.h"

int main(void) {
    lsfg_pacer pacer;
    lsfg_pacer_reset(&pacer);
    pacer.fixed_base=60;
    pacer.min_base=54;
    dm_source_budget budget={0};
    uint64_t source_ns=1000000000;
    unsigned emitted[3]={0}, expired=0, predicted=0, joined=0;
    const double target=1./60.;
    for (uint64_t ticket=1; ticket<=720; ++ticket) {
        unsigned phase=ticket<=240?0:ticket<=360?1:2;
        uint64_t service_ns=phase==1?25000000:16666667;
        uint64_t refresh=ticket>=301&&ticket<=390?16666667:8333333;
        source_ns+=service_ns;
        lsfg_plan plan=lsfg_pacer_plan(&pacer,3,2,0,source_ns/1e9);
        assert(plan.generations<=1);
        unsigned planned=plan.generations&&refresh!=16666667;
        double hold=dm_fg_output_hold(target,pacer.smoothed_interval,60,planned,refresh,0);
        uint64_t deadline=dm_present_optional_deadline(source_ns,hold,planned);
        uint64_t record_at=source_ns+((phase==1)?13000000:1000000);
        unsigned submitted=planned&&dm_present_generation_fits(record_at,deadline,4.0);
        if (planned&&!submitted) ++predicted;
        // A separate WSI delay can reject an output after successful dispatch.
        uint64_t submit_at=record_at+(ticket%17==0?17000000:5000000);
        unsigned accepted=submitted&&submit_at<deadline;
        double real_period=dm_present_recovery_period(target,hold,submitted,accepted,submit_at,deadline);
        if (submitted&&!accepted) {
            assert(fabs(real_period-hold)<1e-8);
            ++expired;
        }
        if (!submitted) assert(fabs(real_period-target)<1e-8);
        emitted[phase]+=accepted;

        uint64_t serial=ticket*2;
        assert(vk_pace_dependency_ns(refresh,serial,serial,0,1,12000000,0,0,0)==0);
        dm_source_budget_begin(&budget,ticket,phase,1000*target,0,0,1920,1080);
        assert(dm_source_budget_track_fg(&budget,ticket,2,1,submitted,
                                         submitted?serial:0,50,1920,1080,submitted));
        assert(dm_source_budget_display(&budget,ticket,1.0));
        if (submitted&&!accepted) {
            uint64_t epoch=0;
            assert(isnan(dm_source_budget_full_gpu(&budget,ticket,6.0,&epoch)));
            assert(dm_source_budget_fg_complete(&budget,ticket*2,50,1920,1080,1,4.0)==ticket);
            assert(dm_source_budget_full_gpu(&budget,ticket,6.0,&epoch)==11.0&&epoch==2);
            ++joined;
        }
    }
    assert(emitted[0]>100&&emitted[1]==0&&emitted[2]>180);
    assert(predicted&&expired&&joined==expired);
    printf("accepted=%u/%u/%u predicted_suppression=%u rejected_but_timed=%u sources=720\n",
           emitted[0],emitted[1],emitted[2],predicted,joined);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            case = Path(directory) / 'source_trace.c'
            case.write_text(code)
            executable = case.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(android),
                            str(case), str(android / 'lsfg/lsfg_pacer.c'), '-lm',
                            '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('sources=720', result.stdout)
