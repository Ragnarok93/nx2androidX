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
static uint32_t g_pace_id;
static uint64_t now=1000000000;
static uint64_t mono_ns(void) { return now; }
static uint64_t pace_snap(uint64_t t) { return vk_pace_snap(t,g_refresh_ns,g_pace_anchor); }
typedef struct { uint32_t presentID; uint64_t desiredPresentTime; } VkPresentTimeGOOGLE;
'''+pace+r'''
static uint64_t output(int with_meta,int optional,uint64_t ticket,uint64_t optional_deadline_ns,
                       uint64_t stall_submit,double period) {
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
    return 0;
}
'''
        self.compile_run(code)

    def test_real_batch_forwards_only_incomplete_cutoff(self):
        present = (ANDROID/'gfx_vk_present.c').read_text()
        start = present.index('    double real_period = dm_present_recovery_period(')
        end = present.index('    // Retired FG cost',start)
        block = present[start:end]
        code = r'''
#include <assert.h>
#include <stddef.h>
#include "gfx_vk_present_admission.h"
static uint64_t now=1000,seen_cutoff;
static double seen_period;
static uint64_t mono_ns(void) { return now; }
typedef struct { int img; } Image;
static int present_one(Image *source,int img,const int *rect,int picture,int flip_y,
                       double period,uint64_t ticket,int with_meta,uint64_t source_ticket,
                       uint64_t cutoff,const char **reason,int dependency) {
    (void)source;(void)img;(void)rect;(void)picture;(void)flip_y;(void)dependency;
    assert(ticket && with_meta && source_ticket==ticket && !reason);
    seen_cutoff=cutoff;seen_period=period;return 1;
}
static void batch(int ng,int accepted_generated,uint64_t optional_deadline) {
    Image im={1},*source=&im;
    int rect[4]={0},picture=0,flip_y=0,source_dependency=0;
    double period=.025,hold=.0125;
    uint64_t ticket=42;
'''+block+r'''
    assert(accepted_real);
}
int main(void) {
    batch(1,0,1000); assert(seen_cutoff==1000 && seen_period==.0125);
    batch(1,0,1001); assert(seen_cutoff==1001 && seen_period==.025);
    batch(1,1,1000); assert(!seen_cutoff && seen_period==.0125);
    batch(0,0,0); assert(!seen_cutoff && seen_period==.025);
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
