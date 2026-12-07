"""Strict output cadence and bounded transient acquisition retry."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class CommittedPresent(unittest.TestCase):
    def test_retry_and_cadence(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_present_admission.h"
int main(void){
    assert(dm_present_committed_retry(1,1,0));
    assert(dm_present_committed_retry(1,3,150000000));
    assert(!dm_present_committed_retry(1,4,150000000));
    assert(!dm_present_committed_retry(1,2,200000000));
    assert(!dm_present_committed_retry(0,1,0));
    assert(dm_present_committed_due(1000000000,1001000000,1./60)==1016666667);
    assert(dm_present_committed_due(1000000000,1030000000,1./60)==1030000000);
    assert(dm_present_committed_due(0,1030000000,1./60)==1030000000);
    assert(dm_present_committed_due(UINT64_MAX-1,UINT64_MAX-1,.01)==UINT64_MAX-1);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        s=(A/'gfx_vk_present.c').read_text()
        i=s.index('    // Committed FG batches use one monotonic')
        self.assertLess(s.index('clock_nanosleep(',i),s.index('pthread_mutex_lock(&g_vk_queue_mu)',i))
