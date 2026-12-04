import unittest
from types import SimpleNamespace
from unittest.mock import patch

from porter.pipeline import Port

from porter.resources import safe_jobs


class AndroidWorkerBudget(unittest.TestCase):
    def test_worker_budget_recovers_at_the_next_stage(self):
        port = object.__new__(Port)
        port.requested_jobs = 3
        port.o = SimpleNamespace(jobs=3)
        port.env = {}
        with patch('porter.resources.is_android', return_value=True), \
                patch('porter.resources.os.cpu_count', return_value=8), \
                patch('porter.resources.memory_mb', side_effect=[(16384, 2400), (16384, 7200)]):
            port.refresh_worker_budget()
            self.assertEqual(port.env['J'], '1')
            port.refresh_worker_budget()
            self.assertEqual(port.env['J'], '3')

    def test_eight_gib_phone_uses_one_worker(self):
        self.assertEqual(safe_jobs(12, total_mb=7680, available_mb=5000, cpu_count=10, android=True), 1)

    def test_low_available_memory_reduces_worker_count(self):
        self.assertEqual(safe_jobs(8, total_mb=16384, available_mb=2500, cpu_count=8, android=True), 1)

    def test_twelve_gib_phone_is_limited_to_two_workers(self):
        self.assertEqual(safe_jobs(None, total_mb=11264, available_mb=6000, cpu_count=8, android=True), 2)

    def test_unknown_android_memory_fails_safe(self):
        self.assertEqual(safe_jobs(None, total_mb=0, available_mb=None, cpu_count=8, android=True), 1)

    def test_desktop_keeps_cpu_parallelism(self):
        self.assertEqual(safe_jobs(None, total_mb=8192, available_mb=3000, cpu_count=12, android=False), 12)

    def test_explicit_jobs_is_only_an_upper_bound(self):
        self.assertEqual(safe_jobs(1, total_mb=16384, available_mb=6000, cpu_count=8, android=True), 1)
