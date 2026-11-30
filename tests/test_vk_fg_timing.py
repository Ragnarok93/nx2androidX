"""Exercise production timestamp decoding, including wrap and stale samples."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]

class FGTiming(unittest.TestCase):
    def test_completed_batch(self):
        code=r'''
#include <assert.h>
#include <math.h>
#include "gfx_vk_fg_timing.h"
int main(void) {
    dm_fg_timing s={.serial=1,.epoch=2,.scale=50,.width=1920,.height=1080,.generated=2};
    uint64_t ticks[]={100,110,120,140,160,170,200,210};
    assert(dm_fg_timing_decode(&s,ticks,8,64,1000000.0));
    assert(s.copy_ms==10 && s.mip_ms==10 && s.shared_ms==20);
    assert(s.refine_ms==50 && s.output_ms==20 && s.total_ms==110);
    assert(dm_fg_timing_fresh(&s,2,0));
    assert(!dm_fg_timing_fresh(&s,1,0));
    assert(!dm_fg_timing_fresh(&s,2,1));
    s.generated=0;
    uint64_t wrap[]={UINT32_MAX-3,2,4,9};
    assert(dm_fg_timing_decode(&s,wrap,4,32,1000000.0));
    assert(s.copy_ms==6 && s.total_ms==13 && !s.refine_ms && !s.output_ms);
    assert(!dm_fg_timing_fresh(&s,2,0)); // history only is not generated evidence
    uint64_t whole[]={UINT32_MAX-10,19};
    assert(dm_fg_execution_ms(whole,32,1000000.0)==30);
    assert(isnan(dm_fg_execution_ms(whole,0,1000000.0)));
    assert(isnan(dm_fg_execution_ms(whole,64,NAN)));
    uint64_t wrap64[]={UINT64_MAX-3,2,4,9};
    assert(dm_fg_timing_decode(&s,wrap64,4,64,1000000.0));
    assert(s.total_ms==13);
    assert(!dm_fg_timing_decode(&s,wrap,3,32,1.0) && !s.valid);
    assert(!dm_fg_timing_decode(&s,wrap,4,0,1.0));
    assert(!dm_fg_timing_decode(&s,wrap,4,65,1.0));
    assert(!dm_fg_timing_decode(&s,wrap,4,32,NAN));
    s.generated=4;assert(!dm_fg_timing_decode(&s,wrap,4,32,1.0));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'check.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)

    def test_suppressed_source_can_collect_prior_timing_without_waiting(self):
        android = ROOT / 'nxnative/dm/android'
        code = (android / 'dm_framegen.c').read_text()
        start = code.index('static void fg_timing_collect_idle(')
        collector = code[start:code.index('\n}\n', start) + 3]
        harness = r'''
#include <assert.h>
#include "gfx_vk_fg_timing.h"
enum { NFG = 3, VK_TRUE = 1, VK_SUCCESS = 0, VK_TIMEOUT = 2 };
static struct {
    dm_fg_timing timing_pending[NFG], timing_latest;
    struct { int fence; } fr[NFG];
} F;
static struct { dm_fg_timing timing; } fg_decision;
static struct { int dev; } V;
static unsigned polls, reads, retired;
static int ready;
static void vk_fg_fence_retired(int fence) {
    assert(ready && polls > retired && retired == reads);
    assert(fence == (reads ? 2 : 3));
    ++retired;
}
static int poll(int dev, unsigned count, const int *fence, int all, uint64_t timeout) {
    (void)dev;
    assert(count == 1 && all && timeout == 0);
    assert(*fence == (reads ? 2 : 3));
    ++polls;
    return ready ? VK_SUCCESS : VK_TIMEOUT;
}
static struct { int (*vkWaitForFences)(int,unsigned,const int *,int,uint64_t); } vk = {poll};
static void fg_timing_read(unsigned slot) {
    ++reads;
    F.timing_latest = F.timing_pending[slot];
    F.timing_pending[slot].serial = 0;
}
''' + collector + r'''
int main(void) {
    fg_timing_collect_idle();
    assert(!reads && !polls);
    F.fr[0].fence = 2;
    F.fr[2].fence = 3;
    F.timing_pending[0] = (dm_fg_timing){.serial=20, .valid=1};
    F.timing_pending[2] = (dm_fg_timing){.serial=19, .valid=1};
    fg_timing_collect_idle();
    assert(polls == 1 && !reads && !retired && !fg_decision.timing.valid);
    ready = 1;
    fg_timing_collect_idle();
    assert(polls == 2 && reads == 1 && retired == 1 && fg_decision.timing.serial == 19);
    fg_timing_collect_idle();
    assert(polls == 3 && reads == 2 && retired == 2 && fg_decision.timing.serial == 20);
    fg_timing_collect_idle();
    assert(polls == 3 && reads == 2 && retired == 2);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'case.c'
            path.write_text(harness)
            exe = path.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(android), str(path), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
