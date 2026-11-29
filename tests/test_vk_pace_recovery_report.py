"""Recovery releases have no computed grid or earliest estimate."""
import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('trace_runtime', ROOT/'devtools/trace_runtime.py')
trace = importlib.util.module_from_spec(spec)
spec.loader.exec_module(trace)

class RecoveryReport(unittest.TestCase):
    def test_optional_cutoff_not_a_measured_grid_gap(self):
        rows = trace.present_schedule_report([
            '[dm] PACE_REBASE source=42 id=7 kind=real reason=optional-cutoff grid_ns=0 earliest_ns=0 desired_ns=0 dependency_ns=1000000 refresh_ns=10000000 wsi_result=0 compose_ns=2000000 compose_measured=1',
            '[dm] PACE_REBASE source=44 id=9 kind=real reason=source-discontinuity grid_ns=0 earliest_ns=0 desired_ns=0 dependency_ns=1000000 refresh_ns=10000000 wsi_result=0',
            '[dm] PACE_REBASE source=43 id=8 kind=real reason=deadline grid_ns=10000000 earliest_ns=12000000 desired_ns=15000000 dependency_ns=1000000 refresh_ns=10000000 wsi_result=0',
        ])['pacing_rebases']
        by_reason = {row['reason']: row for row in rows}
        self.assertIn('source-discontinuity', by_reason)
        self.assertEqual(by_reason['source-discontinuity']['earliest_minus_grid_ms']['count'], 0)
        self.assertIn('optional-cutoff', by_reason)
        self.assertEqual(by_reason['optional-cutoff']['earliest_minus_grid_ms']['count'], 0)
        self.assertEqual(by_reason['optional-cutoff']['estimated_dependency_ms']['count'], 1)
        self.assertEqual(by_reason['deadline']['earliest_minus_grid_ms']['p50'], 2.0)
