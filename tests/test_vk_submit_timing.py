"""Exercise the production replay submit accounting with known CPU intervals."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class ReplaySubmitTiming(unittest.TestCase):
    def test_stage_totals_and_window_reset(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_submit_timing.h"
int main(void) {
    vk_submit_timing stats={0};
    vk_submit_timing_add(&stats,100,130,200,2);
    vk_submit_timing_add(&stats,300,305,310,1);
    vk_submit_timing_add(&stats,500,499,600,99);
    vk_submit_timing_add(&stats,500,550,540,99);
    assert(stats.calls==2&&stats.cbs==3&&stats.lock_ns==35&&stats.driver_ns==75);
    assert(stats.max_lock_ns==30&&stats.max_driver_ns==70);
    vk_submit_timing snapshot=vk_submit_timing_take(&stats);
    assert(snapshot.calls==2&&snapshot.driver_ns==75&&stats.calls==0&&stats.max_driver_ns==0);
    vk_submit_timing_add(&stats,0,0,0,0);
    assert(stats.calls==1&&stats.cbs==0&&!stats.lock_ns&&!stats.driver_ns);
    puts("queue timing accounting PASS");
}
'''
        android = ROOT / 'nxnative/dm/android'
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 'submit.c'
            c.write_text(code)
            exe = c.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(android),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_report_never_waits_for_presentation(self):
        android=ROOT/'nxnative/dm/android'
        source=(android/'gfx_vk_core.c').read_text()
        start=source.index('void vk_replay_submit_report(uint64_t source) {')
        report=source[start:source.index('\n}',start)+2]
        fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <stdarg.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "gfx_vk_submit_timing.h"
static vk_submit_timing g_replay_submit_timing[2];
static int g_vk_queue_mu, capture, busy, blocking, tries, locked, logs, direct_logs;
int vk_pass_dump_user_active(void){return capture;}
int pthread_mutex_lock(int *m){(void)m;blocking++;locked=1;return 0;}
int pthread_mutex_trylock(int *m){(void)m;tries++;if(busy)return EBUSY;locked=1;return 0;}
int pthread_mutex_unlock(int *m){(void)m;assert(locked);locked=0;return 0;}
static void vk_diag_summary(const char *fmt,...){
    char line[1024]; va_list ap; va_start(ap,fmt);
    vsnprintf(line,sizeof line,fmt,ap); va_end(ap);
    assert(!locked); assert(strstr(line,"source=4"));
    assert(strstr(line,logs==0?"kind=final calls=5":"kind=early calls=3")); logs++;
}
#define VKLOG(...) do {direct_logs++; if(0)vk_diag_summary(__VA_ARGS__);} while(0)
'''
        cases=r'''
int main(void){
    g_replay_submit_timing[0].calls=4;
    busy=1;capture=0;vk_replay_submit_report(1);
    assert(!blocking&&!logs&&tries==1&&g_replay_submit_timing[0].calls==4);
    capture=1;vk_replay_submit_report(2);
    assert(!blocking&&!logs&&tries==2&&g_replay_submit_timing[0].calls==4);
    busy=0;capture=0;vk_replay_submit_report(3);
    assert(!blocking&&!logs&&tries==3&&!g_replay_submit_timing[0].calls);
    capture=1;g_replay_submit_timing[0].calls=5;g_replay_submit_timing[1].calls=3;
    vk_replay_submit_report(4);
    assert(!blocking&&!direct_logs&&logs==2&&tries==4&&!g_replay_submit_timing[0].calls&&!g_replay_submit_timing[1].calls);
    vk_replay_submit_report(5);assert(logs==2&&tries==5);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c'
            p.write_text(fixture+report+cases)
            exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(android),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)


    def test_only_noncritical_replay_summaries_are_queued(self):
        android=ROOT/'nxnative/dm/android'
        core=(android/'gfx_vk_core.c').read_text()
        for tag in ('REPLAY_SUBMIT_WINDOW','REPLAY_PART_STALL','REPLAY_SUB_LOCK',
                    'REPLAY_SLOT_STALL','REPLAY_SUBMIT_STALL'):
            self.assertIn('vk_diag_summary("[perf] '+tag+' ',core)
        self.assertIn('replay_fail("Vulkan replay submit", r)', core)
        self.assertIn('VKLOG("[RED] %s failed (%d); replay stopped', core)
        present=(android/'gfx_vk_present.c').read_text()
        self.assertIn('VKLOG("[perf] REPLAY_CPU ',present)
