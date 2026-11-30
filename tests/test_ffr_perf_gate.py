import csv
import io
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'devtools'))
from ffr_perf_gate import capture, compare, SETTINGS


class PerformanceGate(unittest.TestCase):
    def make(self, directory, name, sha, intervals, *, mixed=False, fg=False, driver='3'):
        out = io.StringIO()
        fields = (*SETTINGS, 'lifecycle_epoch', 'fg_reason', 'generated_accepted',
                  'present_accepted', 'source_monotonic_us', 'ticket')
        writer = csv.DictWriter(out, fields, delimiter='\t'); writer.writeheader()
        stamp = 1000000
        for i, dt in enumerate([0, *intervals]):
            stamp += dt
            row = dict.fromkeys(SETTINGS, '0')
            row.update(lifecycle_epoch='2', fg_reason='generated' if fg else 'disabled',
                       generated_accepted=int(fg), present_accepted=1,
                       source_monotonic_us=stamp, ticket=i+1)
            if mixed and i == 2: row['requested_upscaler'] = 'FSR 1'
            writer.writerow(row)
        path = Path(directory)/name
        with zipfile.ZipFile(path, 'w') as archive:
            archive.writestr('metadata/scaling_frames.tsv',
                f'# runtime_git_commit={sha}\n# runtime_elf_build_id={sha}\n'
                f'# vulkan_driver_id={driver}\n# vulkan_driver_version=7\n'+out.getvalue())
        return path

    def test_improvement_regression_and_tail_stall(self):
        with tempfile.TemporaryDirectory() as d:
            base = capture(self.make(d, 'base.zip', 'a', [20000]*600))
            self.assertTrue(compare(base, capture(self.make(d, 'better.zip', 'b', [19000]*600))))
            self.assertFalse(compare(base, capture(self.make(d, 'slower.zip', 'c', [21000]*600))))
            self.assertFalse(compare(base, capture(self.make(d, 'stall.zip', 'd', [16000]*599+[1000000]))))

    def test_mixed_settings_and_frame_generation_rejected(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaisesRegex(ValueError, 'mixed settings'):
                capture(self.make(d, 'mixed.zip', 'a', [20000]*600, mixed=True))
            with self.assertRaisesRegex(ValueError, 'frame generation'):
                capture(self.make(d, 'fg.zip', 'b', [20000]*600, fg=True))

    def test_insufficient_and_driver_mismatch_rejected(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaisesRegex(ValueError, 'insufficient'):
                capture(self.make(d, 'short.zip', 'a', [20000]*599))
            base = capture(self.make(d, 'base.zip', 'a', [20000]*600))
            other = capture(self.make(d, 'other.zip', 'b', [19000]*600, driver='4'))
            with self.assertRaisesRegex(ValueError, 'drivers differ'):
                compare(base, other)


if __name__ == '__main__': unittest.main()
