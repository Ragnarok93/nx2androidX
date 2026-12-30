"""Exercise the actual pacing decision and real-batch cutoff forwarding."""
from pathlib import Path
import subprocess, tempfile, unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / 'nxnative/dm/android'

class OptionalRecovery(unittest.TestCase):
    def test_expired_incomplete_batch_releases_phase(self):
        present = (ANDROID/'gfx_vk_present.c').read_text()
        start = present.index('static uint64_t pace_desired(')
        end = present.index('// One presented image', start)
        pace = present[start:end]
        start = present.index('    vk_pace_decision decision = {0};')
        end = present.index('    VkPresentTimesInfoGOOGLE pti', start)
        output = present[start:end]
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include "gfx_vk_pace_policy.h"
#define VKLOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
static struct { int has_dtiming; } V={1};
static int g_swap=1,g_pace_on=1;
static uint64_t g_refresh_ns=10000000,g_pace_anchor=1000000000;
static uint64_t g_pace_target,g_pace_ideal,g_pace_n,g_pace_resync,g_pace_slip,g_pace_ready,g_pace_horizon;
static uint32_t g_pace_id,g_pace_anchor_id;
static int g_pace_source_recovery, fifo_recovery, committed, flexible;
static uint64_t now=1000000000;
static uint64_t mono_ns(void) { return now; }
static int vk_pass_dump_user_active(void) { return 0; }
static uint64_t pace_snap(uint64_t t) { return vk_pace_snap(t,g_refresh_ns,g_pace_anchor); }
typedef struct { uint32_t presentID; uint64_t desiredPresentTime; } VkPresentTimeGOOGLE;
'''+pace+r'''
static uint64_t output(int with_meta,int optional,uint64_t ticket,uint64_t optional_deadline_ns,
                       uint64_t stall_submit,double period) {
    // Feedback arrives for the previous output, on the same grid.
    g_pace_anchor=now-(now-g_pace_anchor)%g_refresh_ns;
    g_pace_anchor_id=g_pace_id;
    uint64_t remaining_ns=0,compose_ns=1000000;
    (void)with_meta;(void)optional;(void)ticket;(void)optional_deadline_ns;(void)stall_submit;
'''+output+r'''
    return ptm.desiredPresentTime;
}
static void seed(void) { g_pace_target=g_pace_ideal=now+30000000; }
int main(void) {
    seed();
    assert(output(1,0,42,now,now,.01)==0); // deadline exhausted by skipped generated work
    assert(!g_pace_target&&!g_pace_ideal);
    assert(output(1,0,43,0,now,.01)>now); // next healthy output resumes timed pacing
    assert(g_pace_target && g_pace_ideal);
    seed(); assert(output(1,0,44,now+1,now,.01)>now); // cutoff not reached
    seed(); assert(output(1,0,45,0,now,.025)>now); // ordinary real source
    seed(); assert(output(0,1,0,now,now,.01)>now); // generated output cannot release phase
    seed(); assert(output(0,0,0,now,now,-1)==0 && g_pace_target); // redraw leaves phase alone
    seed(); assert(output(1,0,0,now,now,.01)>now); // not a real source ticket
    g_pace_source_recovery=1;
    seed(); assert(output(0,1,0,0,now,.01)>now); // generated cannot consume real recovery
    assert(g_pace_source_recovery);
    seed(); assert(output(1,0,46,0,now,.01)==0); // rejected source or genuine source gap
    assert(!g_pace_target&&!g_pace_ideal);
    g_pace_source_recovery=0;
    assert(output(1,0,47,0,now,.01)>now); // timed cadence resumes
    fifo_recovery=1;
    seed();assert(!output(1,0,48,0,now,1./60.)&&!g_pace_target&&!g_pace_ideal);
    fifo_recovery=0;assert(output(1,0,49,0,now,1./60.)>now);
    committed=1; seed(); assert(!output(1,0,50,0,now,.01)&&!g_pace_target&&!g_pace_ideal);
    committed=0; flexible=1;
    seed(); assert(!output(1,0,51,0,now,.025)&&!g_pace_target&&!g_pace_ideal);
    flexible=0; assert(output(1,0,52,0,now,.025)>now);
    const unsigned rates[]={30,40,60}, panels[]={60,90,120};
    for(unsigned i=0;i<3;i++) for(unsigned j=0;j<3;j++) {
        double period=1.0/rates[i];
        uint64_t step=(uint64_t)(period*1e9);
        now=UINT64_C(10000000000);
        g_refresh_ns=UINT64_C(1000000000)/panels[j];
        g_pace_anchor=now;
        g_pace_target=g_pace_ideal=0;
        g_pace_source_recovery=1;
        assert(!output(1,0,48,0,now,period));
        g_pace_source_recovery=0;
        now+=step;
        assert(output(1,0,49,0,now,period)>now);
        uint64_t first=g_pace_target,previous=first,resync=g_pace_resync;
        for(unsigned k=1;k<=120;k++) {
            now+=step;
            assert(output(1,0,49+k,0,now,period)>now);
            assert(g_pace_target>previous);
            previous=g_pace_target;
        }
        uint64_t expected=first+120*step;
        uint64_t error=previous>expected?previous-expected:expected-previous;
        assert(error<=g_refresh_ns && g_pace_resync==resync);
    }
    return 0;
}
'''
        self.compile_run(code)

    def test_committed_batch_never_overtakes_generated_output(self):
        present = (ANDROID/'gfx_vk_present.c').read_text()
        start = present.index('    int accepted_real=0;',present.index('    // Generation has already committed'))
        end = present.index('    // Retired FG cost',start)
        block = present[start:end]
        code = r'''
#include <assert.h>
#include <stddef.h>
#include <stdatomic.h>
#include "gfx_vk_present_admission.h"
#define VKLOG(...) ((void)0)
static uint64_t seen_cutoff;
static int g_pace_source_recovery, accept=1, calls;
static _Atomic int g_fg_images;
static uint64_t g_committed_last_present_ns;
static double seen_period;
static uint64_t source_age;
static uint64_t mono_ns(void){return 1000000000+source_age;}
typedef struct { int img; } Image;
static int present_one(Image *source,int img,const int *rect,int picture,int flip_y,
                       double period,uint64_t ticket,int with_meta,uint64_t source_ticket,
                       uint64_t cutoff,const char **reason,int dependency) {
    (void)source;(void)img;(void)rect;(void)picture;(void)flip_y;(void)dependency;
    assert(ticket && with_meta && source_ticket==ticket && !reason);
    ++calls;seen_cutoff=cutoff;seen_period=period;return accept;
}
static void batch(int ng,int accepted_generated,int fg_capacity_check) {
    Image im={1},*source=&im;
    int rect[4]={0},picture=0,flip_y=0,source_dependency=0;
    double period=.025,hold=.0125;
    struct {unsigned period_us;} cadence={25000};
    uint64_t source_ns=1000000000,ticket=42;
    calls=0;atomic_store(&g_fg_images,ng+1);g_committed_last_present_ns=123;
'''+block+r'''
    assert(accepted_real==(ng==accepted_generated && accept));
    assert(calls==(ng==accepted_generated));
    assert(atomic_load(&g_fg_images)==(accepted_real?ng+1:1));
    assert(g_committed_last_present_ns==(accepted_real?123:0));
}
int main(void) {
    batch(1,0,1); assert(!calls && g_pace_source_recovery);
    batch(3,2,1); assert(!calls && g_pace_source_recovery);
    batch(1,1,1); assert(seen_cutoff==DM_PRESENT_COMMITTED_BATCH && seen_period==.0125);
    batch(0,0,1); assert(seen_cutoff==DM_PRESENT_COMMITTED_BATCH && seen_period==.025);
    batch(1,1,1); assert(seen_cutoff==DM_PRESENT_COMMITTED_BATCH && seen_period==.0125);
    batch(0,0,0); assert(!seen_cutoff && seen_period==.025);
    accept=0; batch(0,0,1); assert(g_pace_source_recovery);
    accept=1; batch(0,0,1); assert(!g_pace_source_recovery);
    assert(seen_cutoff==DM_PRESENT_RECOVERY_BATCH && seen_period==.025);
    source_age=62000000; batch(0,0,1);
    assert(seen_cutoff==DM_PRESENT_RECOVERY_BATCH && seen_period==.025);
    // Even an old source cannot shorten an already committed generated batch.
    batch(1,1,1); assert(seen_cutoff==DM_PRESENT_COMMITTED_BATCH && seen_period==.0125);
    source_age=0; batch(0,0,1);
    assert(seen_cutoff==DM_PRESENT_COMMITTED_BATCH && seen_period==.025);
    return 0;
}
'''
        self.compile_run(code)

    def test_source_discontinuity_arms_recovery_without_hiding_fps(self):
        present = (ANDROID/'gfx_vk_present.c').read_text()
        start = present.index('            if (source_reset & DM_RECON_SOURCE_PAUSE)')
        end = present.index('            // A failed oversized target',start)
        block = present[start:end]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include "gfx_vk_source_continuity.h"
#include "gfx_vk_native_fifo.h"
static vk_native_fifo_guard g_native_fifo;
static uint64_t g_pace_target=10,g_pace_ideal=10,g_pace_anchor=10;
static uint32_t g_pace_id=100,g_pace_anchor_first=80;
static _Atomic uint64_t g_hud_last_ns=42;
static uint64_t g_committed_last_present_ns=123;
static int g_pace_source_recovery;
static void reset(unsigned source_reset) {
'''+block+r'''
}
int main(void) {
    reset(DM_RECON_SOURCE_STALL);
    assert(g_pace_source_recovery && g_hud_last_ns==42);
    g_pace_source_recovery=0;
    reset(DM_RECON_SOURCE_GAP);
    assert(g_pace_source_recovery && g_hud_last_ns==42);
    g_native_fifo.enabled=g_native_fifo.active=1;
    reset(DM_RECON_SOURCE_PAUSE|DM_RECON_SOURCE_GAP);
    assert(g_native_fifo.enabled&&!g_native_fifo.active&&!g_native_fifo.count);
    assert(g_pace_anchor_first==101 && g_native_fifo.first==101 && !g_pace_anchor);
    assert(!g_pace_source_recovery && !g_pace_target && !g_pace_ideal && !g_hud_last_ns);
    assert(!g_committed_last_present_ns);
    reset(DM_RECON_SOURCE_GEOMETRY);
    assert(!g_pace_source_recovery);
    return 0;
}
'''
        self.compile_run(code)

    def compile_run(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c'; src.write_text(code); exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(ANDROID),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
