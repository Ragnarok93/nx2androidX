"""Keep NVN acquire dependency waits separately attributed while preserving the guest replay-drain policy."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]
HLE=ROOT/'nxnative/dm/gfx/nvn/hle_nvn.c'

class AcquireWaitAttribution(unittest.TestCase):
    def test_existing_waits_and_governor_contract(self):
        s=HLE.read_text()
        a=s.split('NVN(nvnWindowAcquireTexture,',1)[1].split('NVN(nvnQueueAcquireTexture,',1)[0]
        self.assertIn('job_wait(tk & ~ASYNC_FENCE, ~0ull);\n        job_ns += now_ns() - w0;',a)
        self.assertIn('vk_present_source_wait(tk);',a)
        self.assertIn('mtl_present_wait(tk);',a)
        self.assertIn('retire_ns += now_ns() - w0;',a)
        self.assertIn('pq_ns=job_ns+retire_ns;',a)
        self.assertIn('g_pq_wait_ns += pq_ns;',a)
        self.assertIn('job_wait(nvn_jobs_queued(), ~0ull);g_acq_drain_ns+=now_ns()-w0;',a)
        self.assertIn('dm_perf_frame_start(pace_ns, pq_ns)',a)
        self.assertLess(a.index('g_pq_wait_ns += pq_ns;'),a.index('g_acq_drain_ns+='))
        for label in ('@pq_job_wait_ms','@pq_retire_wait_ms','@acq_replay_drain_ms'):
            self.assertIn(label,s)
        self.assertIn('g_pq_job_ns=g_pq_retire_ns=g_acq_drain_ns=0;',s)

    def test_native_source_release_is_not_full_retirement(self):
        present=(ROOT/'nxnative/dm/android/gfx_vk_present.c').read_text()
        i=present.index('static int present_one(')
        b=present[i:present.index('\n}',i)]
        self.assertLess(b.index('if (vkQueueSubmit(V.q'),b.index('vk_native_present_submit('))
        self.assertLess(b.index('vk_native_present_submit('),b.index('if (with_meta && ticket && period>=0) present_source_submitted(ticket);'))
        # Acquisition retries may sleep before a source is submitted;
        # only the post-submit cadence wait must follow publication.
        self.assertLess(b.index('present_source_submitted(ticket);'),b.index('clock_nanosleep(',b.index('if (vkQueueSubmit(V.q')))
        self.assertLess(b.index('present_source_submitted(ticket);'),b.index('vkQueuePresentKHR('))
        s=HLE.read_text()
        self.assertIn('if (latest_present) mtl_present_wait(latest_present);',s)
