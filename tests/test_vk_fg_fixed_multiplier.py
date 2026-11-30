"""Fixed multiplier contract against the real LSFG pacer, not a GPU mock."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class FixedMultiplier(unittest.TestCase):
    def test_slow_source_and_rejected_outputs_do_not_reduce_count(self):
        code = r'''
#include "lsfg.h"
#include <assert.h>
#include <stdio.h>
static void steady(int mult,int fixed,int decoupled,int slow) {
    lsfg_pacer p={.fixed_base=fixed,.min_base=fixed?fixed*.9f:30,.decoupled=decoupled};
    double now=1;
    lsfg_pacer_plan(&p,3,mult,0,now);
    for(int i=0;i<120;i++) { now+=1.0/60; lsfg_pacer_plan(&p,3,mult,0,now); }
    for(int i=0;i<240;i++) {
        now+=1.0/slow;
        if(i%13==0)p.issued=0;
        lsfg_plan r=lsfg_pacer_plan(&p,3,mult,0,now);
        if(r.generations!=(size_t)(mult-1)||!r.warm||p.base_blocked) {
            fprintf(stderr,"fixed=%d mult=%d slow=%d sample=%d generated=%zu blocked=%d\n",fixed,mult,slow,i,r.generations,p.base_blocked);
            assert(0 && "valid source cadence must not reduce fixed multiplier");
        }
    }
}
int main(void) {
    for(int m=2;m<=4;m++) {steady(m,60,0,40);steady(m,0,0,24);steady(m,0,1,24);steady(m,30,0,20);}
    lsfg_pacer p={.fixed_base=60,.min_base=54,.base_blocked=1,.next_probe=99};
    assert(!lsfg_pacer_plan(&p,3,4,0,1).warm);
    assert(lsfg_pacer_plan(&p,3,4,0,1.025).generations==3);
    assert(!p.base_blocked&&!p.next_probe);
    assert(lsfg_pacer_plan(&p,1,4,0,1.05).generations==1);
    assert(!lsfg_pacer_plan(&p,3,4,0,1.05).warm);
    assert(!lsfg_pacer_plan(&p,3,4,0,1.25).warm);
    assert(!lsfg_pacer_plan(&p,0,4,0,2).warm);
    puts("fixed generation policy PASS");
}
'''
        lsfg = ROOT / 'nxnative/dm/android/lsfg'
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 'fixed.c'
            c.write_text(code)
            exe = c.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(lsfg),str(c),str(lsfg/'lsfg_pacer.c'),
                            '-lm','-o',str(exe)],check=True)
            run = subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)
