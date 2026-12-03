"""Retain WSI timing evidence without interpreting it as measured GPU cost."""
import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('trace_runtime', ROOT/'devtools/trace_runtime.py')
trace = importlib.util.module_from_spec(spec)
spec.loader.exec_module(trace)


def record(source, ident, kind, accepted, requested, desired, actual, earliest, margin):
    return (f'[dm] DISPLAY_FEEDBACK source={source} id={ident} kind={kind} '
            f'accepted_ns={accepted*1000000} requested_ns={requested*1000000} '
            f'desired_ns={desired*1000000} actual_ns={actual*1000000} '
            f'earliest_ns={earliest*1000000} margin_ns={margin*1000000}')


class DisplayDelayReport(unittest.TestCase):
    def test_preserves_distinct_delay_components_and_source_runs(self):
        report = trace.present_schedule_report([
            record(40, 100, 'real', 100, 130, 130, 136, 116, 4),
            record(41, 101, 'real', 140, 170, 170, 176, 156, 3),
            record(42, 102, 'generated', 180, 210, 210, 216, 196, 3),
            record(42, 103, 'real', 200, 230, 230, 236, 216, 3),
            record(43, 104, 'real', 240, 250, 250, 270, 260, 1),
            record(44, 105, 'real', 280, 0, 0, 296, 296, 0),
        ])
        self.assertIn('display_delay', report)
        real = report['display_delay']['real']
        self.assertEqual(real['valid_records'], 5)
        self.assertEqual(real['timed_records'], 4)
        self.assertEqual(real['untimed_records'], 1)
        self.assertEqual(real['accepted_to_earliest_ms']['p50'], 16)
        self.assertEqual(real['requested_hold_ms']['count'], 4)
        self.assertEqual(real['requested_hold_ms']['p50'], 14)
        self.assertEqual(real['after_eligible_ms']['p50'], 6)
        self.assertEqual(real['positive_margin_hold_records'], 3)
        self.assertEqual(real['longest_adjacent_real_hold_run'], 2)
        self.assertEqual(report['display_delay']['generated']['positive_margin_hold_records'], 1)
        self.assertEqual(report['display_delay']['redraw']['valid_records'], 0)

    def test_unknown_inconsistent_or_zero_margin_never_proves_headroom(self):
        report = trace.present_schedule_report([
            record(1, 0xffffffff, 'real', 100, 130, 130, 136, 116, 4),
            record(2, 0, 'real', 140, 170, 170, 176, 156, 3),
            record(3, 1, 'real', 180, 210, 211, 216, 196, 3),
            record(4, 2, 'real', 220, 250, 250, 256, 0, 3),
            record(5, 3, 'real', 260, 290, 290, 286, 276, 3),
            record(6, 4, 'real', 300, 330, 330, 336, 296, 3),
            record(7, 5, 'real', 340, 370, 370, 376, 356, 0),
            record(8, 6, 'real', 380, 410, 410, 416, 396, 3),
        ])
        self.assertIn('display_delay', report)
        real = report['display_delay']['real']
        self.assertEqual(real['records'], 8)
        self.assertEqual(real['valid_records'], 4)
        self.assertEqual(real['invalid_records'], 4)
        self.assertEqual(real['positive_margin_hold_records'], 3)
        self.assertEqual(real['longest_adjacent_real_hold_run'], 2)
        self.assertEqual(real['requested_hold_ms']['count'], 4)
        self.assertEqual(real['present_margin_ms']['count'], 4)


    def test_display_intervals_require_adjacent_ids_and_handle_wrapped_margin(self):
        wrapped_margin = (1 << 64) - 1500000
        report = trace.present_schedule_report([
            record(40, 0xffffffff, 'real', 100, 130, 130, 136, 116, 4),
            record(41, 0, 'generated', 130, 150, 150, 153, 145, 3),
            record(41, 1, 'real', 151, 165, 165, 170, 160, 0).replace(
                'margin_ns=0', f'margin_ns={wrapped_margin}'),
            record(42, 3, 'real', 180, 200, 200, 203, 195, 2),
            record(43, 4, 'real', 190, 205, 205, 255, 240, 2),
        ])
        cadence = report['display_intervals']
        self.assertEqual(cadence['ms']['count'], 3)
        self.assertEqual(cadence['ms']['p50'], 17)
        self.assertEqual(cadence['intervals_ge_50ms'], 1)
        real = report['display_delay']['real']
        self.assertEqual(real['invalid_margin_records'], 1)
        self.assertEqual(real['present_margin_ms']['max'], 4)
        self.assertEqual(real['positive_margin_hold_records'], 2)
