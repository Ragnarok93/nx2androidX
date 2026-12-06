"""Delayed presentation feedback must survive the bounded WSI query cooldown."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / 'nxnative/dm/android'

class FeedbackCapacity(unittest.TestCase):
    def test_delayed_mappings_and_high_rate_anchor(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_display_feedback.h"
#include "gfx_vk_pace_policy.h"
int main(void) {
    dm_display_feedback f={0};
    const uint32_t first=UINT32_MAX-150;
    // More than two seconds of 144 Hz output, crossing present ID wrap.
    for (unsigned i=0;i<300;i++) {
        uint64_t source=1+i/2, ns=1000000ULL+i*6944444ULL;
        dm_display_map(&f,first+i,(i&1)?source:0,source,ns,ns,ns+1000000);
    }
    assert(!f.counts[0].evicted && !f.counts[1].evicted);
    for (unsigned i=0;i<300;i++) {
        const dm_display_output *r=dm_display_record(&f,first+i,3000000000ULL+i);
        assert(r && r->source==1+i/2 && (!!r->ticket)==(i&1));
    }
    assert(f.counts[0].displayed==150 && f.counts[1].displayed==150);
    assert(!f.counts[0].pending && !f.counts[1].pending);
    assert(!dm_display_record(&f,first,4000000000ULL));
    assert(f.duplicate==1);
    dm_display_clear(&f);
    assert(!dm_display_record(&f,first,4000000000ULL));
    assert(vk_pace_anchor_fresh(1000000000,1400000000,100,148,8333333));
    assert(vk_pace_anchor_fresh(1000000000,1400000000,UINT32_MAX-20,37,6944444));
    assert(!vk_pace_anchor_fresh(1000000000,1500000001,100,148,8333333));
    assert(!vk_pace_anchor_fresh(1000000000,1400000000,100,300,8333333));
    assert(!vk_pace_anchor_fresh(1000000000,1250000000,100,133,16666667));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c'; p.write_text(code); exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(ANDROID),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
