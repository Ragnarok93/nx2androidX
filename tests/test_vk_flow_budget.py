"""Host regression for the production image-driven reconstruction budget policy."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ANDROID = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class FlowBudgetTests(unittest.TestCase):
    def test_sustained_overload_and_generation_scoped_recovery(self):
        source = r'''
#include <assert.h>
#include "gfx_vk_flow_budget.h"
static void check_cadence_pressure(void) {
    const int rates[] = {30, 40, 60};
    for (unsigned rate = 0; rate < sizeof rates / sizeof rates[0]; ++rate) {
        dm_flow_cadence cadence = dm_flow_cadence_estimate(0.0, rates[rate]);
        assert(cadence.period_us && cadence.budget_ms > 3.3f);
        dm_flow_workload workload = {.iw = 1280, .ih = 720, .ow = 1920, .oh = 1080,
            .cadence_us = cadence.period_us};
        dm_flow_budget p = {0};
        dm_flow_budget_set_workload(&p, &workload);
        // Overlapped CPU/GPU work uses their maximum. One transient miss
        // does not change residency, including with extra generated presents.
        unsigned work_us = (cadence.period_us * 8) / 10;
        assert(!dm_flow_frame_stressed(cadence.period_us, work_us, work_us, 1, 0));
        for (uint64_t frame = 1; frame <= 200; ++frame) {
            unsigned queued = frame == 20 ? 2 : frame % 2;
            dm_flow_budget_pressure(&p, frame,
                dm_flow_frame_stressed(cadence.period_us, work_us, work_us, queued, frame == 55));
            dm_flow_budget_observe(&p, p.generation, frame, frame + 1, cadence.budget_ms,
                frame % 2 ? 3.35 : 2.6);
            assert(dm_flow_budget_allow(&p, frame + 1));
        }
        for (uint64_t frame = 201; frame <= 204; ++frame) {
            assert(dm_flow_frame_stressed(cadence.period_us, work_us, work_us, 2, 1));
            dm_flow_budget_pressure(&p, frame, 1);
            // Multiple generated presents from this real frame do not
            // count as additional pressure.
            dm_flow_budget_pressure(&p, frame, 1);
            assert(dm_flow_budget_allow(&p, frame) == (frame != 204));
        }
        assert(!dm_flow_budget_allow(&p, 323));
        assert(!dm_flow_budget_allow(&p, 324));
        for (uint64_t t=295;t<=324;t++) dm_flow_budget_pressure(&p,t,0);
        assert(dm_flow_budget_allow(&p, 324));
        assert(dm_flow_frame_stressed(cadence.period_us, 0, cadence.period_us, 0, 0));
    }
    assert(!dm_flow_frame_stressed(0, 0, 0, 0, 0));
    assert(dm_flow_waiting_sources(0, 1) == 0);
    assert(dm_flow_waiting_sources(2, 1) == 1);
    assert(dm_flow_waiting_sources(3, 1) == 2);
    assert(dm_flow_waiting_sources(2, 0) == 2);
    assert(dm_flow_cadence_estimate(0.0, 0).budget_ms == 2.0f);
    assert(dm_flow_cadence_estimate(1.0 / 60, 30).period_us == 33333);
}

static void check_critical_veto(void) {
    dm_flow_budget p = {0};
    dm_flow_workload k = {.iw=1280,.ih=720,.ow=1920,.oh=1080,.cadence_us=25000};
    // Critical memory is a hard veto even before the first workload exists.
    assert(dm_flow_budget_block_critical(&p,1,1) && !p.valid);
    dm_flow_budget_set_workload(&p,&k);
    assert(!dm_flow_budget_block_critical(&p,2,0));
    assert(dm_flow_budget_block_critical(&p,2,1) && p.pressure==2);
    assert(dm_flow_budget_block_critical(&p,2,1) && p.pressure==2);
    assert(dm_flow_budget_block_critical(&p,3,1));
    assert(dm_flow_budget_block_critical(&p,4,1));
    assert(dm_flow_budget_block_critical(&p,5,1) && p.retry_after==125);
    for(uint64_t i=96;i<=125;i++) dm_flow_budget_pressure(&p,i,0);
    assert(dm_flow_budget_recovery_due(&p,125));
    assert(dm_flow_budget_block_critical(&p,125,1));
    assert(!dm_flow_budget_recovery_due(&p,125) && p.retry_after==125);
    for(uint64_t i=126;i<=155;i++) dm_flow_budget_pressure(&p,i,0);
    assert(!dm_flow_budget_block_critical(&p,155,0));
    assert(dm_flow_budget_allow(&p,155));
}

int main(void) {
    check_critical_veto();
    check_cadence_pressure();
    dm_flow_budget p = {0};
    dm_flow_workload key = {.iw=1280, .ih=720, .ow=1920, .oh=1080,
        .cadence_us=33333, .source_format=1, .output_format=1};
    dm_flow_budget_set_workload(&p, &key);
    assert(dm_flow_budget_allow(&p, 100));
    uint64_t gen = p.generation;
    // Affordable over several former retry intervals, with isolated spikes.
    for (uint64_t t=100; t<600; ++t) {
        dm_flow_budget_observe(&p, gen, t, t+1, 2.5f, t%13==0 ? 4.0 : 1.8);
        assert(dm_flow_budget_allow(&p, t+1));
    }
    // A missing sample is not a measurement, and a duplicate cannot count twice.
    for (uint64_t t=600; t<604; ++t) {
        dm_flow_budget_observe(&p, gen, t, t+1, 2.5f, 3.8);
        dm_flow_budget_observe(&p, gen, t, t+1, 2.5f, 3.8);
        assert(dm_flow_budget_allow(&p, t+1));
    }
    dm_flow_budget_observe(&p, gen, 604, 605, 2.5f, 3.8);
    assert(!dm_flow_budget_allow(&p, 605));
    assert(p.retry_after == 725);
    // Pause and skipped source tickets reset history, not measured overload.
    uint64_t before_pause=p.generation;
    dm_flow_budget_source_reset(&p,DM_RECON_SOURCE_PAUSE);
    assert(p.valid && p.generation!=before_pause && p.retry_after==725);
    dm_flow_budget_source_reset(&p,DM_RECON_SOURCE_GAP);
    assert(p.valid && p.retry_after==725 && p.overload_events==1);
    // In-flight results from before the demotion cannot extend the cooldown.
    dm_flow_budget_observe(&p, gen, 605, 610, 2.5f, 9.0);
    assert(p.retry_after == 725);
    assert(!dm_flow_budget_allow(&p, 724));
    assert(!dm_flow_budget_recovery_due(&p,724));
    assert(!dm_flow_budget_recovery_due(&p,725));
    for (uint64_t t=696;t<=725;t++) dm_flow_budget_pressure(&p,t,0);
    assert(dm_flow_budget_recovery_due(&p,725));
    // A competing recovery veto leaves the original retry epoch intact.
    dm_flow_budget_pressure(&p,726,0);
    assert(dm_flow_budget_recovery_due(&p,726)&&p.retry_after==725);
    assert(dm_flow_budget_allow(&p, 726));
    assert(!dm_flow_budget_recovery_due(&p,726));
    uint64_t probe = p.generation;
    assert(probe != gen);
    for (uint64_t t=725; t<730; ++t)
        dm_flow_budget_observe(&p, probe, t, t+1, 2.5f, 3.8);
    assert(!dm_flow_budget_allow(&p, 730));
    assert(p.retry_after == 970);
    // Repeated failed probes retain bounded recovery opportunities.
    for (uint64_t t=941;t<=970;t++) dm_flow_budget_pressure(&p,t,0);
    assert(dm_flow_budget_allow(&p, 970));
    uint64_t probe2 = p.generation;
    for (uint64_t t=970; t<975; ++t)
        dm_flow_budget_observe(&p, probe2, t, t+1, 2.5f, 3.8);
    assert(p.retry_after == 1455);
    for (uint64_t t=1426;t<=1455;t++) dm_flow_budget_pressure(&p,t,0);
    assert(dm_flow_budget_allow(&p, 1455));
    uint64_t probe3 = p.generation;
    for (uint64_t t=1455; t<1460; ++t)
        dm_flow_budget_observe(&p, probe3, t, t+1, 2.5f, 3.8);
    assert(p.retry_after == 2420 && !dm_flow_budget_allow(&p, 2420));
    dm_flow_budget_source_reset(&p,DM_RECON_SOURCE_PAUSE);
    assert(p.retry_after==2420 && !dm_flow_budget_allow(&p,2420));
    for (uint64_t t=2391;t<=2420;t++) dm_flow_budget_pressure(&p,t,0);
    assert(dm_flow_budget_allow(&p,2420));
    // A genuine geometry change can trigger a new probe immediately.
    dm_flow_budget_source_reset(&p,DM_RECON_SOURCE_GEOMETRY);
    assert(!p.valid);
    key.iw = 1024;
    dm_flow_budget_set_workload(&p, &key);
    assert(dm_flow_budget_allow(&p, 5001));
    dm_flow_budget_observe(&p, probe, 5001, 5002, 2.5f, 20.0);
    assert(p.slow == 0);
    uint64_t recovered = p.generation;
    for (uint64_t t=5001; t<5070; ++t)
        dm_flow_budget_observe(&p, recovered, t, t+1, 2.5f, 1.8);
    assert(p.backoff == 120 && dm_flow_budget_allow(&p, 5070));
    // A post-sharpen pass changes cost generation, not temporal history identity.
    key.sharpen = 1;
    dm_flow_budget_set_workload(&p, &key);
    assert(p.generation != recovered && dm_flow_budget_allow(&p, 5071));
    uint64_t current = p.generation;
    dm_flow_budget_retire_samples(&p);
    dm_flow_budget_observe(&p, current, 5071, 5072, 2.5f, 9.0);
    assert(p.slow == 0 && p.valid);
    unsigned failures = 0;
    assert(dm_flow_resource_defer(&failures, 100) == 108);
    assert(dm_flow_resource_defer(&failures, 108) == 124);
    assert(dm_flow_resource_defer(&failures, 124) == 156);
    assert(dm_flow_resource_defer(&failures, 156) == 220);
    assert(dm_flow_resource_defer(&failures, 220) == 284);
    dm_flow_budget_invalidate(&p);
    assert(!p.valid && p.generation != recovered);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'case.c').write_text(source)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ANDROID), str(root / 'case.c'), '-o', str(root / 'case')], check=True)
            subprocess.run([str(root / 'case')], check=True, timeout=10)


    def test_presentation_preserves_critical_pressure_through_headroom(self):
        p=(ANDROID/'gfx_vk_present.c').read_text()
        self.assertIn('if (dm_recon_pressure_critical(&pressure)) return DM_FLOW_PRESSURE_CRITICAL;',p)
        self.assertIn('if(limit.stressed)g_spatial.flow_pressure|=DM_FLOW_PRESSURE_CADENCE|DM_FLOW_PRESSURE_GPU;',p)
        s=(ANDROID/'gfx_vk_spatial.h').read_text()
        self.assertIn('g_spatial.flow_pressure & DM_FLOW_PRESSURE_CRITICAL',s)
        self.assertIn('dm_flow_quality_pressure(g_spatial.flow_pressure)',s)
        self.assertIn('int budget_allows = wants_flow && !critical_block && g_flow.policy.valid',s)
        self.assertLess(s.index('int critical_block ='),s.index('spatial_flow_ready(iw, ih, w, h, format, crop, flip_y, physical != NULL, ticket)'))
        self.assertIn('reason = "temporal critical memory pressure"',s)
        self.assertIn('if (critical_block && g_flow.ctx)',s)
        trim=s.split('if (critical_block && g_flow.ctx)',1)[1].split('int recovery_due',1)[0]
        self.assertIn('spatial_flow_release();',trim)
        self.assertIn('if (!g_flow.ctx)',trim)
        self.assertIn('dm_flow_budget_retire_samples(&g_flow.policy)',trim)
        release=s.split('static void spatial_flow_release(void) {',1)[1].split('static void spatial_flow_defer',1)[0]
        self.assertLess(release.index('g_spatial.image[i].last_use'),release.index('vk_gsr2_destroy'))
        self.assertNotIn('UINT64_MAX',release)
        self.assertIn('VK_TRUE, 0)',release)

    def test_idle_temporal_owners_are_trimmed_at_source_boundaries(self):
        p=(ANDROID/'gfx_vk_present.c').read_text()
        boundary=p.split('vk_replay_work_cpu_boundary(n,replay_ns,replay_cpu_known,active_cpu_ns,active_cpu_known);',1)[1]
        self.assertLess(boundary.index('vk_guest_flow_source_trim(n);'),boundary.index('if (!im)'))
        s=(ANDROID/'gfx_vk_spatial.h').read_text()
        native=s.split('if (w <= (uint32_t)crop[2] && h <= (uint32_t)crop[3]) {',1)[1].split('if (ticket < g_spatial.retry_after',1)[0]
        self.assertIn('if (g_flow.ctx && (g_spatial.flow_pressure & DM_FLOW_PRESSURE_CRITICAL))',native)
        self.assertLess(native.index('spatial_flow_release();'),native.index('return NULL;'))

    def test_replay_checks_critical_memory_before_resource_creation(self):
        s=(ANDROID/'gfx_vk_exec.c').read_text().split('static VkDescriptorSet guest_flow_record(',1)[1].split('static int prepare_draw(',1)[0]
        self.assertLess(s.index('dm_flow_budget_block_critical('),s.index('vk_gsr2_create_replay('))
        self.assertLess(s.index('dm_flow_budget_block_critical('),s.index('vk_gsr2_record_replay('))
        self.assertEqual(s.count('vk_fg_pressure_snapshot()'),1)


if __name__ == '__main__':
    unittest.main()
