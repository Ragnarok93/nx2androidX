import unittest
from devtools import trace_runtime as tr

class RuntimeTrace(unittest.TestCase):
    def test_contiguous_source_cadence_and_unknowns(self):
        def row(t, ns, **kw):
            return dict(ticket=str(t), source_enqueue_ns=str(ns), docked_at_enqueue='1', mode='Off', requested_upscaler='GSR 2', active_upscaler='GSR 1', fg_period_ms='16.667', present_accepted='1', fg_planned='1', generated_accepted='1', **kw)
        rows=[row(1,100000000),row(2,116000000),row(4,148000000),row(5,164000000,source_reset_flags='2'),row(6,180000000),row(7,196000000)]
        rows[-1]['present_accepted']='0';rows[-1]['generated_accepted']='0'
        rows[-1]['active_upscaler']='GSR 2'
        report=tr.summarize(rows)
        self.assertEqual(report['source_interval_ms']['count'],3)
        self.assertEqual(report['source_interval_ms']['p50'],16)
        self.assertEqual(report['present_accepted'],{'known':6,'count':5})
        self.assertEqual(report['gsr2_active'],{'known':6,'count':1})
        self.assertEqual(report['queue_wait_ms']['count'],0)
        self.assertIsNone(report['queue_wait_ms']['p95'])
        self.assertEqual(report['generated_accepted'],{'known':6,'count':5})
    def test_queue_intervals_and_missing_fields(self):
        rows=[{'ticket':'1','queue_source_ns':'1000000','queue_entry_ns':'2000000','queue_dequeue_ns':'5000000','queue_cpu_retire_ns':'9000000'},
              {'ticket':'2','queue_source_ns':'10000000','queue_entry_ns':'12000000','queue_dequeue_ns':'11000000','queue_cpu_retire_ns':'0'}]
        r=tr.summarize(rows)
        self.assertEqual(r['queue_wait_ms']['count'],1)
        self.assertEqual(r['queue_wait_ms']['p50'],3)
        self.assertEqual(r['enqueue_wait_ms']['p50'],1.5)
        self.assertEqual(r['cpu_retire_ms']['p50'],8)
        self.assertEqual(r['present_accepted'],{'known':0,'count':0})
        self.assertEqual(r['gsr2_active'],{'known':0,'count':0})
    def test_duplicate_ticket_rejected(self):
        with self.assertRaises(ValueError):tr.summarize([{'ticket':'1'},{'ticket':'1'}])

    def test_stall_preserved_but_lifecycle_crossing_excluded(self):
        rows=[{'ticket':'1','source_enqueue_ns':'1000000','lifecycle_epoch':'2'},
              {'ticket':'2','source_enqueue_ns':'1101000000','lifecycle_epoch':'2','source_reset_flags':'128'},
              {'ticket':'3','source_enqueue_ns':'3101000000','lifecycle_epoch':'4','source_reset_flags':'4'}]
        r=tr.summarize(rows)
        self.assertEqual(r['source_intervals_ge_1000ms'],1)
        self.assertEqual(r['source_interval_ms']['max'],1100)
    def test_report_identity_and_malformed_rows(self):
        r=tr.report(b'# runtime_git_commit=abc\nticket\tdocked_at_enqueue\n1\t0\n2\t1\n')
        self.assertEqual(r['metadata']['runtime_git_commit'],'abc')
        self.assertEqual(len(r['workloads']),2)
        with self.assertRaises(ValueError):tr.report(b'ticket\tdocked_at_enqueue\n1\n')
