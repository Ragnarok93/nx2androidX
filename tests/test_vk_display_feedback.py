"""WSI output feedback identifies real/generated sources without duplicate credit."""
import subprocess
import tempfile
import unittest
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]

class DisplayFeedback(unittest.TestCase):
    def test_output_source_identity_and_retirement(self):
        android = ROOT / 'nxnative/dm/android'
        code = r'''
#include <assert.h>
#include <stdio.h>
#ifdef HAVE_DISPLAY_FEEDBACK
#include "gfx_vk_display_feedback.h"
#endif
int main(void) {
#ifndef HAVE_DISPLAY_FEEDBACK
    fprintf(stderr,"missing source-correlated WSI output feedback\n"); return 1;
#else
    dm_display_feedback f={0};
    dm_display_map(&f,41,0,100,1000,1000,2000); // generated output
    dm_display_map(&f,42,100,100,1100,1100,3000); // real output
    const dm_display_output *r=dm_display_record(&f,42,3100);
    assert(r&&r->ticket==100&&r->source==100&&r->desired_ns==3000&&r->accepted_ns==1100);
    assert(!dm_display_record(&f,42,9999)); // duplicate result cannot change timestamp or slip counters
    assert(r->actual_ns==3100);
    r=dm_display_record(&f,41,2100); // feedback can be out of order
    assert(r&&!r->ticket&&r->source==100&&r->actual_ns==2100);
    assert(!dm_display_record(&f,41,2100));
    dm_display_map(&f,43,0,0,1200,1200,0); // redraw
    r=dm_display_record(&f,43,1300); assert(r&&!r->source&&!r->ticket);
    dm_display_map(&f,44,101,101,1000,1000,2000);
    assert(!dm_display_record(&f,44,0));
    dm_display_map(&f,44+DM_DISPLAY_FEEDBACK_SLOTS,102,102,1000,1000,2000);
    assert(!dm_display_record(&f,44,2500));
    r=dm_display_record(&f,44+DM_DISPLAY_FEEDBACK_SLOTS,2500);assert(r&&r->source==102);
    dm_display_clear(&f);
    assert(!dm_display_record(&f,42,3100));
    assert(!dm_display_record(&f,0,3100)); // zero is not an implicit valid ID
    dm_display_map(&f,UINT32_MAX,103,103,1000,1000,2000);
    dm_display_map(&f,0,0,104,2000,2000,3000); // wrapped present ID
    assert(dm_display_record(&f,UINT32_MAX,2000)->ticket==103);
    r=dm_display_record(&f,0,3000);assert(r&&r->source==104&&!r->ticket);
    assert(f.counts[0].accepted==4 && f.counts[0].displayed==3 && f.counts[0].evicted==1);
    assert(f.counts[1].accepted==2 && f.counts[1].displayed==2);
    assert(f.duplicate==2 && f.invalid==1 && f.unknown==3);
    dm_display_map(&f,10,0,105,4000,4000,5000);
    dm_display_map(&f,10,0,105,4000,4000,5000); // duplicate map
    assert(f.counts[1].pending==1);
    dm_display_map(&f,10+DM_DISPLAY_FEEDBACK_SLOTS,0,0,4000,4000,5000); // redraw evicts generated
    assert(f.counts[1].evicted==1 && f.counts[1].pending==0);
    dm_display_map(&f,11,106,106,4000,4000,5000);
    dm_display_clear(&f);
    assert(f.counts[0].reset==1 && !f.counts[0].pending);
    dm_display_accept_untimed(&f,0,107);
    dm_display_accept_untimed(&f,108,108);
    dm_display_accept_untimed(&f,0,0); // redraw excluded
    assert(f.counts[0].untimed==1 && f.counts[1].untimed==1);
    dm_display_map(&f,12,0,109,6000,6000,7000);
    for (unsigned k=0;k<2;k++) {
        dm_display_counts *c=&f.counts[k];
        assert(c->accepted==c->displayed+c->pending+c->evicted+c->reset+c->untimed);
    }
    assert(f.counts[1].pending==1);
    assert(dm_display_record(&f,12,7100));
    assert(f.counts[1].pending==0 && f.counts[1].displayed==3);
    dm_display_feedback f2={0};
    dm_display_map(&f2,40,0,100,1000,2000,0);
    assert(!dm_display_record(&f2,40,999));
    assert(f2.counts[1].pending==1 && !f2.counts[1].displayed && f2.invalid==1);
    // QueuePresent may return after scanout; pre-return feedback is valid.
    r=dm_display_record(&f2,40,1500);
    assert(r && r->actual_ns==1500 && r->accepted_ns==2000);
    dm_display_map(&f2,41,101,101,3000,4000,0);
    assert(!dm_display_record(&f2,41,2999));
    assert(f2.counts[0].pending==1 && !f2.counts[0].displayed);
    assert(dm_display_record(&f2,41,3000));
    assert(f2.counts[0].displayed==1 && f2.counts[1].displayed==1 && f2.invalid==2);
    assert(!dm_display_record(&f2,41,5000) && f2.duplicate==1);
#endif
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(android),str(p),'-o',str(exe)]
            if (android/'gfx_vk_display_feedback.h').exists():cmd.append('-DHAVE_DISPLAY_FEEDBACK')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
