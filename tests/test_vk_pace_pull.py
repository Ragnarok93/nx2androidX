"""Exercise production desired-time scheduling after persistent excess lead."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / 'nxnative/dm/android'


class CadencePull(unittest.TestCase):
    def test_pull_consumes_only_spare_display_slots(self):
        source = (ANDROID / 'gfx_vk_present.c').read_text()
        start = source.index('static uint64_t pace_desired(')
        body = source[start:source.index('\n}', start)+2]
        code = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "gfx_vk_pace_policy.h"
#define VKLOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
static struct { int has_dtiming; } V={1};
static int g_swap=1,g_pace_on=1;
static uint64_t g_refresh_ns=10000000,g_pace_anchor,g_pace_target,g_pace_ideal;
static uint64_t g_pace_n,g_pace_resync,g_pace_slip,g_pace_horizon,g_pace_ready;
static uint32_t g_pace_id,g_pace_anchor_id;
static uint64_t now=10000000000;
static uint64_t mono_ns(void) { return now; }
static int vk_pass_dump_user_active(void) { return 0; }
static uint64_t pace_snap(uint64_t t) { return vk_pace_snap(t,g_refresh_ns,g_pace_anchor); }
''' + body + r'''
static vk_pace_decision decision;
static uint64_t step(uint64_t period) {
    now+=period;
    g_pace_anchor=now-(now-g_pace_anchor)%g_refresh_ns;
    g_pace_anchor_id=g_pace_id++;
    return pace_desired(period/1e9,0,3000000,&decision);
}
int main(void) {
    // A previous hitch left four refreshes of lead. With one unused display
    // slot between source frames, the scheduler may pull back one at a time.
    g_pace_anchor=now;
    g_pace_target=g_pace_ideal=now+40000000;
    unsigned pulls=0;
    uint64_t previous=g_pace_target;
    for(unsigned i=0;i<180;i++) {
        assert(step(20000000)>now);
        assert(g_pace_target>=decision.earliest_ns);
        uint64_t delta=g_pace_target-previous;
        assert(delta==10000000 || delta==20000000);
        if(delta==10000000) ++pulls;
        previous=g_pace_target;
    }
    assert(pulls==2 && g_pace_target-now==20000000 && !g_pace_resync);
    // No spare slot at refresh rate: never omit or move a required frame
    // into its predecessor's vsync just to reduce accumulated lead.
    assert(!pace_desired(0,0,3000000,&decision));
    g_pace_target=g_pace_ideal=now+40000000;
    previous=g_pace_target;
    for(unsigned i=0;i<180;i++) {
        assert(step(10000000)>now);
        assert(g_pace_target-previous==10000000);
        previous=g_pace_target;
    }
    assert(g_pace_target-now==40000000);
    // A missed deadline rebases instead of applying stale pull evidence.
    now+=200000000;
    assert(step(10000000)>now && decision.action==VK_PACE_DEADLINE_REBASE);
    assert(g_pace_target>=decision.earliest_ns);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as folder:
            path=Path(folder)/'pace.c'
            path.write_text(code)
            exe=path.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined','-I',str(ANDROID),str(path),'-lm','-o',str(exe)],check=True)
            run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)
