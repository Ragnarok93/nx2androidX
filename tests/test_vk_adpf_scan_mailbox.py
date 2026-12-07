"""Pressure-worker ADPF snapshots do not block replay or carry invalid evidence."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class AdpfScanMailbox(unittest.TestCase):
    def test_nonblocking_handoff(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_adpf_scan.h"
int main(void){
 dm_adpf_scan_mailbox m=DM_ADPF_SCAN_INIT;dm_adpf_scan_sample s={.epoch=2,.at=100,.count=512},out;
 assert(!dm_adpf_scan_request(&m));assert(!dm_adpf_scan_claim(&m));
 dm_adpf_scan_online(&m);assert(dm_adpf_scan_request(&m));assert(dm_adpf_scan_request(&m));assert(dm_adpf_scan_claim(&m));assert(!dm_adpf_scan_claim(&m));
 for(int i=0;i<512;i++)s.rows[i]=(dm_adpf_task){i+1,100+(uint64_t)i};
 dm_adpf_scan_publish(&m,&s);pthread_mutex_lock(&m.mu);assert(!dm_adpf_scan_take(&m,&out));pthread_mutex_unlock(&m.mu);
 assert(dm_adpf_scan_take(&m,&out)&&out.count==512&&out.epoch==2&&out.at==100);
 for(int i=0;i<512;i++)assert(out.rows[i].tid==i+1&&out.rows[i].ticks==100+(uint64_t)i);
 assert(!dm_adpf_scan_take(&m,&out));s.epoch=3;dm_adpf_scan_publish(&m,&s);assert(!dm_adpf_scan_take(&m,&out));
 s.epoch=4;s.at=200;s.count=1;dm_adpf_scan_publish(&m,&s);s.at=300;dm_adpf_scan_publish(&m,&s);
 assert(dm_adpf_scan_take(&m,&out)&&out.epoch==4&&out.at==300&&out.count==1);
 s.count=513;dm_adpf_scan_publish(&m,&s);assert(!dm_adpf_scan_take(&m,&out));
 puts("mailbox request coalescing, nonblocking take, 512 rows, lifecycle tags, overwrite and bounds PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_worker_owns_procfs_collection(self):
        perf=(A/'perf_android.c').read_text()
        worker=perf.split('void dm_perf_task_sample(void) {',1)[1].split('\n}',1)[0]
        self.assertLess(worker.index('dm_adpf_scan_claim('),worker.index('hint_task_snapshot('))
        self.assertLess(worker.index('hint_task_snapshot('),worker.index('dm_adpf_scan_publish('))
        scan=perf.split('static void hint_threads_scan(',1)[1].split('\n}',1)[0]
        self.assertIn('sample.epoch==epoch && sample.at>last',scan)
        self.assertIn('scan_epoch=epoch;np=nsampled=0;last=0;frames=0;',scan)
        self.assertIn('if (!dm_adpf_scan_request(&g_adpf_scan))',scan)
        core=(A/'gfx_vk_core.c').read_text().split('static void *zcf_pressure_main(',1)[1].split('\n}',1)[0]
        self.assertIn('dm_perf_task_sample();',core)
