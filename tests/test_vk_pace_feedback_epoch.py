"""Display grid must follow only fresh, mapped, current-epoch timing."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
ANDROID=ROOT/'nxnative/dm/android'

class PaceFeedbackEpoch(unittest.TestCase):
    def test_refresh_and_anchor_validation(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_pace_policy.h"
int main(void) {
    uint64_t refresh=8333333,anchor=0;
    assert(!vk_pace_refresh_update(&refresh,UINT64_MAX));
    assert(!vk_pace_refresh_update(&refresh,0));
    assert(refresh==8333333);
    assert(vk_pace_refresh_update(&refresh,16666667));
    assert(!vk_pace_refresh_update(&refresh,16666700));
    assert(vk_pace_refresh_update(&refresh,33333333));
    assert(!vk_pace_feedback_time_valid(0,1000));
    assert(!vk_pace_feedback_time_valid(UINT64_MAX,1000));
    assert(!vk_pace_anchor_update(&anchor,100,99,900,1000));
    assert(!vk_pace_anchor_update(&anchor,100,100,1001,1000));
    assert(!anchor);
    assert(vk_pace_anchor_update(&anchor,100,101,900,1000));
    assert(!vk_pace_anchor_update(&anchor,100,100,800,1000));
    assert(anchor==900);
    anchor=0;
    assert(vk_pace_anchor_update(&anchor,UINT32_MAX,0,950,1000));
    assert(!vk_pace_anchor_update(&anchor,UINT32_MAX,UINT32_MAX-1,960,1000));
    assert(anchor==950);
    assert(vk_pace_anchor_fresh(1000000000,1250000000,100,120,16666667));
    assert(!vk_pace_anchor_fresh(1000000000,1500000001,100,120,16666667));
    assert(!vk_pace_anchor_fresh(1000000000,1250000000,100,133,16666667));
    assert(vk_pace_anchor_fresh(1000000000,1250000000,UINT32_MAX,0,25000000));
    assert(!vk_pace_anchor_fresh(1000000000,1250000000,100,99,25000000));
    assert(!vk_pace_anchor_fresh(1000000000,999999999,100,101,25000000));
    assert(vk_pace_anchor_fresh(1000000000,3000000000,100,102,1000000000));
    assert(!vk_pace_anchor_fresh(1000000000,5000000001,100,102,1000000000));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(ANDROID),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_production_poll_uses_mapping_and_refresh_epoch(self):
        source=(ANDROID/'gfx_vk_present.c').read_text()
        poll=source.split('static void pace_poll(uint64_t source) {',1)[1].split('// Compute the deadline',1)[0]
        self.assertIn('g_pace_target = g_pace_ideal = g_pace_anchor = 0;',poll)
        self.assertIn('g_pace_anchor_first = g_pace_id + 1;',poll)
        self.assertLess(poll.index('if (!vk_pace_feedback_time_valid'),poll.index('present_time_record('))
        self.assertLess(poll.index('if(!out)continue;'),poll.index('vk_pace_anchor_update('))

    def test_stale_grid_cannot_reserve_deadline(self):
        source=(ANDROID/'gfx_vk_present.c').read_text()
        poll=source.split('static void pace_poll(uint64_t source) {',1)[1].split('// Compute the deadline',1)[0]
        self.assertIn('g_pace_anchor_id=pt[i].presentID;',poll)
        pace=source.split('static uint64_t pace_desired(',1)[1].split('// One presented image:',1)[0]
        self.assertLess(pace.index('vk_pace_anchor_fresh('),pace.index('g_pace_ideal +='))
        self.assertIn('g_pace_target=g_pace_ideal=0;\n        return 0;',pace)

    def test_only_matching_current_epoch_real_deadlines_add_source_pressure(self):
        source=(ANDROID/'gfx_vk_present.c').read_text()
        poll=source.split('static void pace_poll(uint64_t source) {',1)[1].split('// Compute the deadline',1)[0]
        start=poll.index('            if (out->source && g_refresh_ns')
        end=poll.index('            if(vk_pass_dump_user_active()&&out->source)',start)
        block=poll[start:end]
        code=r'''
#include <assert.h>
#include <stdint.h>
static uint64_t g_refresh_ns=10000000,g_pace_slip,g_pace_real_slip;
static uint32_t g_pace_anchor_first=100;
static void sample(uint32_t id,uint64_t ticket,uint64_t desired,uint64_t reported,uint64_t actual) {
    struct { uint64_t source,ticket,desired_ns; } row={1,ticket,desired},*out=&row;
    struct { uint32_t presentID; uint64_t desiredPresentTime,actualPresentTime; } pt[]={{id,reported,actual}};
    unsigned i=0;
    (void)g_pace_anchor_first;
'''+block+r'''
}
int main(void) {
    uint64_t d=100000000;
    sample(100,1,d,d-10000000,d+2000000);
    assert(!g_pace_slip&&!g_pace_real_slip);
    sample(99,1,d,d,d+20000000);
    assert(!g_pace_slip&&!g_pace_real_slip);
    sample(101,0,d,d,d+20000000);
    assert(g_pace_slip==1&&!g_pace_real_slip);
    sample(102,1,d,d,d+20000000);
    assert(g_pace_slip==2&&g_pace_real_slip==1);
    sample(103,1,0,d,d+20000000);
    sample(104,1,d,d,d-1);
    sample(105,1,d,d,d+10000000);
    assert(g_pace_slip==2&&g_pace_real_slip==1);
    g_pace_anchor_first=UINT32_MAX;
    sample(0,1,d,d,d+20000000);
    assert(g_pace_slip==3&&g_pace_real_slip==2);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        pressure=source.split('static int reconstruction_pressure(',1)[1].split('static void present_window(',1)[0]
        self.assertIn('int missed = g_pace_real_slip > seen_slip;',pressure)
        self.assertIn('seen_slip = g_pace_real_slip;',pressure)
