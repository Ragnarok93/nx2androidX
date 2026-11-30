import csv
import io
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'devtools'))
from ffr_gpu_spikes import analyze


class SourceSpikeAnalysis(unittest.TestCase):
    def capture(self, directory, log, *, identity='abc', duplicate=False):
        path = Path(directory) / 'capture.zip'
        out = io.StringIO()
        fields = ('ticket', 'source_monotonic_us', 'lifecycle_epoch', 'docked_at_enqueue',
                  'requested_upscaler', 'mode', 'guest_w', 'guest_h', 'final_source_w',
                  'final_source_h', 'output_w', 'output_h', 'generated_accepted',
                  'present_accepted', 'sharpness_requested', 'fg_reason')
        writer = csv.DictWriter(out, fields, delimiter='\t')
        writer.writeheader()
        for ticket, stamp, epoch in [(9, 100000, 2), (10, 120000, 2), (11, 140000, 4), (12, 160000, 4)]:
            row = dict.fromkeys(fields, '0')
            row.update(ticket=ticket, source_monotonic_us=stamp, lifecycle_epoch=epoch,
                       docked_at_enqueue=1, requested_upscaler='None', mode='Off',
                       guest_w=1920, guest_h=1080, final_source_w=1920, final_source_h=1080,
                       output_w=1920, output_h=1080, present_accepted=1, fg_reason='disabled')
            writer.writerow(row)
            if duplicate and ticket == 10:
                writer.writerow(row)
        with zipfile.ZipFile(path, 'w') as z:
            z.writestr('metadata/scaling_frames.tsv', '# runtime_git_commit=abc\n# runtime_elf_build_id=def\n'+out.getvalue())
            z.writestr('logs/log.txt', f'[dm] [identity] runtime_git_commit={identity} runtime_elf_build_id=def\n'+log)
            z.writestr('logs/log.prev.txt', self.spike(10, 99))
        return path

    @staticmethod
    def spike(ticket, replay=20, missing=0, limit=0):
        return (f'[dm] GPU_SOURCE_SPIKE source={ticket} guest_first=100 guest_last=101 '
                f'replay_ms={replay:.2f} timed_sum_ms=31.00 timed_passes=2 submissions=2 '
                f'untimed_submits={missing} query_limit_submits={limit}: '
                '#8 20.00 ms (dispatch 10x20x1); #7 11.00 ms (1920x1080 fmt 37, 4 draws);\n')

    def test_join_current_launch_and_keep_unknowns(self):
        with tempfile.TemporaryDirectory() as d:
            result = analyze(self.capture(d, self.spike(10)+self.spike(11, -1, 1)+self.spike(12, limit=1)+self.spike(8)))
        self.assertEqual(result['status'], 'reports_available')
        self.assertEqual(len(result['spikes']), 4)
        rows = {s['source']: s for s in result['spikes']}
        self.assertEqual(rows[10]['frame_interval_ms'], 20)
        self.assertEqual(rows[10]['passes'][0]['ordinal'], 8)
        self.assertEqual(rows[10]['passes'][0]['kind'], 'dispatch')
        self.assertEqual(rows[10]['replay_ms'], 20)
        self.assertEqual(rows[10]['context']['requested_upscaler'], 'None')
        self.assertTrue(rows[10]['complete_timing'])
        self.assertIsNone(rows[11]['frame_interval_ms'])
        self.assertIsNone(rows[11]['replay_ms'])
        self.assertFalse(rows[11]['complete_timing'])
        self.assertFalse(rows[12]['complete_timing'])
        self.assertIsNone(rows[8]['context'])
        self.assertEqual(result['matched_reports'], 3)

    def test_no_reports_is_not_zero_gpu_cost(self):
        with tempfile.TemporaryDirectory() as d:
            result = analyze(self.capture(d, 'ordinary log\n'))
        self.assertEqual(result['status'], 'no_spike_reports')
        self.assertEqual(result['spikes'], [])

    def test_identity_and_duplicate_evidence_rejected(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaisesRegex(ValueError, 'identity'):
                analyze(self.capture(d, self.spike(10), identity='other'))
            with self.assertRaisesRegex(ValueError, 'duplicate source ticket'):
                analyze(self.capture(d, self.spike(10), duplicate=True))
            with self.assertRaisesRegex(ValueError, 'duplicate spike'):
                analyze(self.capture(d, self.spike(10)*2))
            with self.assertRaisesRegex(ValueError, 'malformed spike'):
                analyze(self.capture(d, 'GPU_SOURCE_SPIKE source=10 garbage\n'))

if __name__ == '__main__':
    unittest.main()
