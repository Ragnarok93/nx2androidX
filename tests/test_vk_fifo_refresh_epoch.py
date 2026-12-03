"""Native FIFO evidence must not survive a display refresh epoch change."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class FifoRefreshEpoch(unittest.TestCase):
    def test_refresh_epoch_discards_old_feedback_and_rearms(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_native_fifo.h"
static int late(vk_native_fifo_guard *g, uint32_t id, uint64_t refresh) {
    uint64_t d=100000000, e=d+refresh;
    return vk_native_fifo_feedback(g,id,d,e,e,25000000,refresh);
}
int main(void) {
    const uint64_t r120=8333333, r60=16666667;
    vk_native_fifo_guard g={0};
    vk_native_fifo_mode(&g,1,100);
    for(unsigned i=100;i<115;i++) assert(!late(&g,i,r120));
    assert(late(&g,115,r120)&&g.active);
    vk_native_fifo_refresh_epoch(&g,120);
    assert(g.enabled&&!g.active&&!g.count&&!g.have_last&&!g.late_mask);
    // A delayed WSI report for an output submitted on the old grid.
    assert(!late(&g,119,r60)&&!g.count);
    for(unsigned i=120;i<135;i++) assert(!late(&g,i,r60));
    assert(late(&g,135,r60)&&g.active);
    vk_native_fifo_refresh_epoch(&g,UINT32_MAX-2);
    assert(!late(&g,UINT32_MAX-3,r120)&&!g.count);
    for(unsigned i=0;i<15;i++) assert(!late(&g,UINT32_MAX-2+i,r120));
    assert(late(&g,12,r120)&&g.active);
    vk_native_fifo_mode(&g,0,13);
    vk_native_fifo_refresh_epoch(&g,14);
    assert(!g.enabled&&!g.active&&!late(&g,14,r60));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'case.c'
            p.write_text(code)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(ROOT/'nxnative/dm/android'),
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
