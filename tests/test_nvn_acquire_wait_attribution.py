"""Keep NVN acquire dependency waits separately attributed without changing policy."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]
HLE=ROOT/'nxnative/dm/gfx/nvn/hle_nvn.c'

class AcquireWaitAttribution(unittest.TestCase):
    def test_existing_waits_and_governor_contract(self):
        s=HLE.read_text()
        a=s.split('NVN(nvnWindowAcquireTexture,',1)[1].split('NVN(nvnQueueAcquireTexture,',1)[0]
        self.assertIn('job_wait(tk & ~ASYNC_FENCE, ~0ull);\n        job_ns += now_ns() - w0;',a)
        self.assertIn('mtl_present_wait(tk); retire_ns += now_ns() - w0;',a)
        self.assertIn('pq_ns=job_ns+retire_ns;',a)
        self.assertIn('g_pq_wait_ns += pq_ns;',a)
        self.assertIn('job_wait(nvn_jobs_queued(), ~0ull);g_acq_drain_ns+=now_ns()-w0;',a)
        self.assertIn('dm_perf_frame_start(pace_ns, pq_ns)',a)
        self.assertLess(a.index('g_pq_wait_ns += pq_ns;'),a.index('g_acq_drain_ns+='))
        for label in ('@pq_job_wait_ms','@pq_retire_wait_ms','@acq_replay_drain_ms'):
            self.assertIn(label,s)
        self.assertIn('g_pq_job_ns=g_pq_retire_ns=g_acq_drain_ns=0;',s)
