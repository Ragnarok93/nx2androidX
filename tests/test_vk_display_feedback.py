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
    dm_display_map(&f,41,0,100,1000,2000); // generated output
    dm_display_map(&f,42,100,100,1100,3000); // real output
    const dm_display_output *r=dm_display_record(&f,42,3100);
    assert(r&&r->ticket==100&&r->source==100&&r->desired_ns==3000&&r->accepted_ns==1100);
    assert(!dm_display_record(&f,42,9999)); // duplicate result cannot change timestamp or slip counters
    assert(r->actual_ns==3100);
    r=dm_display_record(&f,41,2100); // feedback can be out of order
    assert(r&&!r->ticket&&r->source==100&&r->actual_ns==2100);
    assert(!dm_display_record(&f,41,2100));
    dm_display_map(&f,43,0,0,1200,0); // redraw
    r=dm_display_record(&f,43,1300); assert(r&&!r->source&&!r->ticket);
    dm_display_map(&f,44,101,101,1000,2000);
    assert(!dm_display_record(&f,44,0));
    dm_display_map(&f,44+DM_DISPLAY_FEEDBACK_SLOTS,102,102,1000,2000);
    assert(!dm_display_record(&f,44,2500));
    r=dm_display_record(&f,44+DM_DISPLAY_FEEDBACK_SLOTS,2500);assert(r&&r->source==102);
    dm_display_clear(&f);
    assert(!dm_display_record(&f,42,3100));
    assert(!dm_display_record(&f,0,3100)); // zero is not an implicit valid ID
    dm_display_map(&f,UINT32_MAX,103,103,1000,2000);
    dm_display_map(&f,0,0,104,2000,3000); // wrapped present ID
    assert(dm_display_record(&f,UINT32_MAX,2000)->ticket==103);
    r=dm_display_record(&f,0,3000);assert(r&&r->source==104&&!r->ticket);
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
