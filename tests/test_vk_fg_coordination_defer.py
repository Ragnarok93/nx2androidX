"""A busy peer is not a graph failure; retry only on fresh quiet samples."""
from pathlib import Path
import subprocess, tempfile, unittest

ROOT = Path(__file__).resolve().parents[1]

class CoordinationDefer(unittest.TestCase):
    def test_retry_requires_fresh_eligibility(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_fg_governor.h"
static dm_fg_flow_request observe(dm_fg_governor *g, int recover) {
    dm_fg_timing s={.serial=g->last+1,.epoch=g->epoch,.scale=50,.generated=1,
        .valid=1,.shared_ms=2,.total_ms=2};
    return dm_fg_governor_observe(g,&s,10,.125,1,recover);
}
int main(void) {
    dm_fg_governor g;
    dm_fg_governor_reset(&g,50,1);
    g.failed_requests=2;
    for(int i=0;i<31;i++) assert(observe(&g,1).reason==FG_FLOW_HOLD);
    assert(observe(&g,1).reason==FG_FLOW_UP);
    dm_fg_governor_defer(&g);
    assert(g.failed_requests==2 && g.backoff==0 && !g.pending);
    assert(observe(&g,1).reason==FG_FLOW_HOLD);
    assert(observe(&g,1).reason==FG_FLOW_UP);
    dm_fg_governor_defer(&g);
    assert(observe(&g,0).reason==FG_FLOW_HOLD); // lost pressure eligibility
    for(int i=0;i<31;i++) assert(observe(&g,1).reason==FG_FLOW_HOLD);
    assert(observe(&g,1).reason==FG_FLOW_UP);
    dm_fg_governor_ack(&g,0,g.epoch); // actual failed graph
    assert(g.failed_requests==3 && g.backoff==8);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'case.c'; src.write_text(code)
            exe = src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(ROOT/'nxnative/dm/android'),str(src),'-o',str(exe)],check=True)
            result = subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
