"""Exercise the actual present-side recovery veto with real coordination dwell."""
from pathlib import Path
import subprocess, tempfile, unittest

ROOT=Path(__file__).resolve().parents[1]

class TemporalFallback(unittest.TestCase):
    def test_coordination_only_fallback_preserves_dwell(self):
        present=(ROOT/'nxnative/dm/android/gfx_vk_present.c').read_text()
        start=present.index('    int temporal_fallback=')
        end=present.index('    int integrated=',start)
        block=present[start:end]
        code=r'''
#include <assert.h>
#include <stddef.h>
#include "gfx_vk_fg_coordination.h"
enum { SP_NATIVE, SP_SGSR1, SP_SGSR2, SP_REPLAY_TEMPORAL=1 };
static int requested=SP_SGSR2, spatial_active=SP_SGSR1;
static struct { int flow_pressure; uint64_t coordination_deferred_ticket, temporal_inapplicable_ticket; } g_spatial;
static dm_fg_coordination state;
static int dm_spatial_mode(void) { return requested; }
static void dm_fg_prepare_workload(uint64_t key,uint64_t now,int blocked) {
    dm_fg_coordination_update(&state,key,now,blocked);
}
static void source(uint64_t ticket,uint64_t source_ns,int source_reset,
                   unsigned replay_flags,int submitted,int valid_fg) {
    uint64_t fg_workload=17;
    void *reconstructed=submitted?&state:0;
    void *fg_source=valid_fg?&state:0;
    (void)ticket;(void)reconstructed;(void)fg_source;
'''+block+r'''
}
int main(void) {
    for(unsigned i=1;i<=5;i++) {
        g_spatial.coordination_deferred_ticket=i;
        source(i,UINT64_C(1000000000)*i,0,0,1,1);
    }
    assert(dm_fg_coordination_recover(&state,UINT64_C(5000000000)));
    source(6,UINT64_C(6000000000),0,0,1,1); // stale ticket
    assert(state.blocked);
    g_spatial.coordination_deferred_ticket=7;
    source(7,UINT64_C(7000000000),0,0,0,1); // unsuccessful submission
    assert(state.blocked);
    g_spatial.coordination_deferred_ticket=8;
    source(8,UINT64_C(8000000000),0,0,1,0); // unavailable FG resolve
    assert(state.blocked);
    g_spatial.coordination_deferred_ticket=9;
    g_spatial.flow_pressure=1;
    source(9,UINT64_C(9000000000),0,0,1,1);
    assert(state.blocked);
    g_spatial.flow_pressure=0;
    g_spatial.coordination_deferred_ticket=10;
    source(10,UINT64_C(10000000000),1,0,1,1);
    assert(state.blocked);
    spatial_active=SP_NATIVE;
    g_spatial.coordination_deferred_ticket=11;
    source(11,UINT64_C(11000000000),0,0,1,1);
    assert(state.blocked);
    source(12,UINT64_C(12000000000),0,SP_REPLAY_TEMPORAL,0,1);
    assert(!state.blocked); // existing replay-integrated exception
    for(unsigned i=13;i<=17;i++) {
        g_spatial.temporal_inapplicable_ticket=i;
        source(i,UINT64_C(1000000000)*i,0,0,0,1);
    }
    assert(dm_fg_coordination_recover(&state,UINT64_C(17000000000)));
    source(18,UINT64_C(18000000000),0,0,0,1);
    assert(state.blocked);
    g_spatial.temporal_inapplicable_ticket=19;
    source(19,UINT64_C(19000000000),0,0,0,0);
    assert(state.blocked);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c'; src.write_text(code); exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                '-I',str(ROOT/'nxnative/dm/android'),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)

    def test_publish_only_clean_submitted_spatial_fallback(self):
        spatial=(ROOT/'nxnative/dm/android/gfx_vk_spatial.h').read_text()
        start=spatial.index('    // Publish a coordination-only deferral')
        end=spatial.index('    spatial_report(requested, mode, reason, ticket);',start)
        block=spatial[start:end]
        code=r'''
#include <assert.h>
#include <stdint.h>
#define SP_TEMPORAL 1
enum { SP_NATIVE, SP_BILINEAR, SP_SGSR1, SP_SGSR2 };
static struct { unsigned report_alloc_attempts, report_alloc_waits;
    uint64_t coordination_deferred_ticket; } g_spatial;
static uint64_t submitted(int recovery_allows,int mode,float sharpness,int rcas,
                          unsigned attempts,unsigned waits) {
    uint64_t ticket=42;
    g_spatial.coordination_deferred_ticket=0;
    g_spatial.report_alloc_attempts=attempts;
    g_spatial.report_alloc_waits=waits;
'''+block+r'''
    return g_spatial.coordination_deferred_ticket;
}
int main(void) {
    assert(submitted(0,SP_SGSR1,0,0,0,0)==42);
    assert(submitted(0,SP_SGSR1,.5f,1,0,0)==42);
    assert(!submitted(1,SP_SGSR1,0,0,0,0));
    assert(!submitted(0,SP_BILINEAR,0,0,0,0));
    assert(!submitted(0,SP_NATIVE,0,0,0,0));
    assert(!submitted(0,SP_SGSR1,0,0,1,0));
    assert(!submitted(0,SP_SGSR1,0,0,0,1));
    assert(!submitted(0,SP_SGSR1,.5f,0,0,0));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c'; src.write_text(code); exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
