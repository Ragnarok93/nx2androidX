"""Regression coverage for late-source recovery, quality pressure and scanout FPS."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ANDROID = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'

class FeatureRecoveryTests(unittest.TestCase):
    def test_policy_and_display_feedback(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_present_admission.h"
#include "gfx_vk_flow_budget.h"
#include "gfx_vk_display_feedback.h"
int main(void) {
    const uint64_t now=1062000000,source=1000000000,last=1050000000;
    assert(dm_present_recovery_needed(source,now,1./30));
    assert(dm_present_committed_due(last,now,1./30)>now);
    assert(!dm_present_recovery_needed(now-1000000,now,1./30));
    assert(dm_present_recovery_needed(source,now,1./40));
    assert(!dm_present_recovery_needed(0,now,1./30));
    assert(!dm_present_recovery_needed(now+1,now,1./30));
    assert(DM_PRESENT_RECOVERY_BATCH!=DM_PRESENT_COMMITTED_BATCH);
    dm_flow_budget p={0};
    dm_flow_workload w={.iw=1280,.ih=720,.ow=1920,.oh=1080,.cadence_us=33333};
    dm_flow_budget_set_workload(&p,&w);
    for(uint64_t t=1;t<=20;t++){
        assert(dm_flow_frame_stressed(33333,15000,15000,2,1));
        assert(!dm_flow_gpu_stressed(33333,15000));
        dm_flow_budget_pressure(&p,t,dm_flow_quality_pressure(DM_FLOW_PRESSURE_CADENCE));
        assert(dm_flow_budget_can_attempt(&p,t));
    }
    assert(dm_flow_gpu_stressed(33333,32000));
    for(uint64_t t=21;t<=24;t++)
        dm_flow_budget_pressure(&p,t,dm_flow_quality_pressure(DM_FLOW_PRESSURE_CADENCE|DM_FLOW_PRESSURE_GPU));
    assert(!dm_flow_budget_can_attempt(&p,24));
    assert(dm_flow_quality_pressure(DM_FLOW_PRESSURE_CRITICAL));
    dm_display_feedback f={0};
    // Alternating real/generated scanout at 60 Hz, with history delivered in a burst.
    for(unsigned i=0;i<=60;i++){
        uint64_t actual=1000000000+((uint64_t)i*1000000000)/60;
        dm_display_map(&f,i,i%2?0:i+1,i+1,actual-1000,actual-500,0);
        assert(dm_display_record(&f,i,actual));
        assert(!dm_display_record(&f,i,actual));
    }
    dm_display_map(&f,61,100,100,2000000100,2000000200,0); // accepted but not displayed
    dm_display_map(&f,62,0,0,2000000100,2000000200,0);   // redraw
    assert(dm_display_record(&f,62,2000000300));
    dm_display_rate rate=dm_display_rate_sample(&f,2000001000);
    assert(rate.valid&&rate.real==30&&rate.generated==30);
    assert(!dm_display_rate_sample(&f,2600000000).valid);
    dm_display_clear(&f);
    assert(!dm_display_rate_sample(&f,2000001000).valid);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / 'probe.c'
            binary = Path(d) / 'probe'
            source.write_text(code)
            subprocess.run(['cc', '-std=c11', '-I', str(ANDROID), str(source),
                            '-lm', '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=5)
    def test_recovery_preserves_committed_submission_and_real_hold(self):
        s = (ANDROID / 'gfx_vk_present.c').read_text()
        self.assertIn('optional_deadline_ns==DM_PRESENT_RECOVERY_BATCH', s)
        self.assertIn('int drain = recovering || (flexible &&', s)
        self.assertIn('due=drain?now:dm_present_committed_due', s)
        self.assertIn('recover_real?DM_PRESENT_RECOVERY_BATCH', s)
        self.assertIn('display=dm_display_rate_sample', s)
        self.assertIn('FPS EST', s)

if __name__ == '__main__':
    unittest.main()
