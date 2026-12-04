"""Delayed replay queries must not discard already retired FG timing."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/'nxnative/dm/android'

class DelayedBudget(unittest.TestCase):
    def test_ordered_join(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_fg_governor.h"
int main(void){
    dm_fg_shadow_row rows[DM_FG_SHADOW_ROWS]={0};
    dm_fg_shadow_register(rows,1,17,100,.025,1);
    dm_fg_shadow_register(rows,2,17,101,.025,1);
    dm_fg_timing s={.serial=2,.epoch=4,.valid=1,.generated=1,.scale=25,.total_ms=1};
    assert(dm_fg_shadow_store(rows,&s,17,102,4,0));
    dm_fg_shadow_row *r=dm_fg_shadow_oldest(rows,17,0);
    assert(r->serial==1&&!r->timing.valid);
    s.serial=1;
    assert(!dm_fg_shadow_store(rows,&s,17,102,5,0));
    assert(dm_fg_shadow_store(rows,&s,17,103,4,0));
    r=dm_fg_shadow_oldest(rows,17,0);
    assert(r->serial==1&&r->timing.valid&&r->ticket==100&&r->accepted==1);
    // No mutation or expiry just because budget is unavailable for a tick.
    assert(dm_fg_shadow_oldest(rows,17,0)==r);
    assert(dm_fg_shadow_oldest(rows,17,1)->serial==2);
    assert(!dm_fg_shadow_oldest(rows,17,2));
    assert(!dm_fg_shadow_store(rows,&s,17,109,4,0));
    assert(!dm_fg_shadow_store(rows,&s,18,104,4,0));
    assert(!dm_fg_shadow_store(rows,&s,17,104,4,1));
    dm_fg_shadow_register(rows,9,17,108,.025,0);
    assert(!dm_fg_shadow_store(rows,&s,17,108,4,0));
    assert(!rows[1].timing.valid&&rows[1].serial==9);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(A),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
    def test_wait_not_gap_and_expiry(self):
        s=(A/'dm_framegen.c').read_text()
        b=s.split('void dm_fg_shadow_present(',1)[1].split('static int teardown(',1)[0]
        self.assertIn('F.shadow.last=row->serial;dm_fg_governor_gap(&F.shadow);return;',b)
        self.assertIn('vk_source_budget_ms(row->ticket,workload,&complete)',b)
        self.assertIn('!complete && ticket-row->ticket<DM_FG_SHADOW_ROWS-1',b)
        self.assertIn('int recover=complete && live && real',b)
        self.assertIn('d.measured_ms/1000.0,real?generated:-1);',b)
        self.assertIn('row->elapsed,row->accepted,recover,complete);',b)
        self.assertIn('dm_fg_governor_observe_delivery(&F.shadow,&s,matched_budget,',b)
        pending=b.split('if (!isfinite(matched_budget)) {',1)[1].split('}',1)[0]
        self.assertNotIn('dm_fg_governor_gap',pending)
        self.assertIn('return;',pending)
