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
    def test_generated_presentation_rejection_and_skipped_tail(self):
        rows = [
            dict(ticket='1', generated_frames='3', generated_accepted='1',
                 fg_present_reason='generated deadline before fence'),
            dict(ticket='2', generated_frames='1', generated_accepted='0',
                 fg_present_reason='generated acquire deadline'),
            dict(ticket='3', generated_frames='2', generated_accepted='2',
                 fg_present_reason='all generated accepted'),
            dict(ticket='4', fg_planned='3', generated_accepted='0',
                 fg_present_reason='generated acquire deadline'),
        ]
        self.assertEqual(tr.summarize(rows)['generated_presentation_rejections'], {
            'known_sources': 3,
            'by_first_rejection': {
                'generated acquire deadline': {'sources': 1, 'skipped_after': 0},
                'generated deadline before fence': {'sources': 1, 'skipped_after': 1},
            },
        })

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

    def test_logs_only_archive_keeps_crash_and_other_sessions_separate(self):
        import io
        import zipfile

        data = io.BytesIO()
        with zipfile.ZipFile(data, 'w') as archive:
            archive.writestr('logs/log.prev.txt', (
                'clipped partial line\n'
                '[dm] [vk] [perf] REPLAY_CPU source=44 elapsed_ns=9000000 active_ns=7000000 active_known=1\n'
                '[dm] [vk] [perf] DISPLAY_FEEDBACK source=44 id=61 kind=real accepted_ns=10000000 requested_ns=18000000 desired_ns=18000000 actual_ns=20000000 earliest_ns=20000000 margin_ns=500\n'
                '[dm] [vk] [perf] display timing: 600 frames, 18 resyncs, 4 shown a vsync or more after their time (cumulative)\n'
                '[dm] [perf] ADPF_SOURCE source=44 cpu_active_ns=3000000 wall_ns=9000000 gpu_span_ns=0 gpu_known=0 structured=0 cpu_complete=0\n'
                '[dm] [vk] replay per frame (last 600): 1283 draws, replay 6.69 ms (descriptor sets 2.87, pipeline keys 0.35), queue submit 1.17 ms, uniform shadows 0 KB; GPU busy 12.02 ms\n'
                '[dm] [vk] graphics pipelines (last 600): 3 built on demand, 0.75 ms creating\n'
                '[dm] [vk] PREWARM_ADMISSION source=600 admitted=2 active=3 demand=4 quiet=5 stale=6\n'
                "[dm] CRASH sig=11 addr=0x9c pc=main+0x142a0e0 lr=main+0x14864b4 sp=0x99 thread 0x4dd3 'game'\n"
                '[dm] CRASH_THREAD host_tid=0x9922 guest_handle=0x1001\n'
                '[dm] CRASH_THREAD host_tid=0x4dd3 guest_handle=0x1018\n'
                '[dm] CRASH_TEXT site=pc module=main build=1122 offset=0x142a0e0 start=0x142a0dc words=00000000,d503201f\n'
            ))
            archive.writestr('logs/log.prev.txt.startup.txt',
                             '[dm] [identity] runtime_git_commit=' + 'a' * 40 +
                             ' runtime_elf_build_id=1122334455667788\n'
                             '[dm] [identity] guest_main_build_id=aa113355bb224466\n'
                             '[dm] [vk] shader_compatibility_version=dmsv-2\n'
                             '[dm] [vk] [driver] selected Vulkan device: sample driver\n'
                             '[dm] [vk] [perf] REPLAY_CPU source=44 elapsed_ns=50000')
            archive.writestr('logs/log.txt',
                             '[dm] [vk] [perf] REPLAY_CPU source=44 elapsed_ns=3000000 active_ns=1000000 active_known=1\n')
        with zipfile.ZipFile(data) as archive:
            crash, startup, active = tr.archive_report(archive)
        self.assertTrue(crash['head_clipped'])
        self.assertTrue(startup['tail_partial_line'])
        self.assertEqual(startup['replay_sources']['count'], 0)
        self.assertEqual(crash['same_run_startup_member'], startup['member'])
        self.assertEqual(crash['startup_identity']['runtime Git SHA'], 'a' * 40)
        self.assertEqual(crash['startup_identity']['runtime ELF build ID'], '1122334455667788')
        self.assertEqual(crash['startup_identity']['guest executable identity'], 'aa113355bb224466')
        self.assertEqual(crash['startup_identity']['shader compatibility version'], 'dmsv-2')
        self.assertEqual(crash['startup_identity']['Vulkan driver'], 'sample driver')
        self.assertNotIn('startup_identity', active)
        self.assertEqual(crash['last_logged_replay_source'], 44)
        self.assertEqual(crash['crash']['host_tid'], '0x4dd3')
        self.assertEqual(crash['crash']['guest_handle'], '0x1018')
        self.assertEqual(crash['crash']['guest_text'][0]['words'][-1], 'd503201f')
        self.assertEqual(crash['display_counter']['resyncs'], 18)
        self.assertEqual(crash['adpf_partial_cpu_samples'], 1)
        self.assertEqual(crash['adpf_active_cpu_ms']['p50'], 3)
        self.assertEqual(crash['graphics_demand']['builds'], 3)
        self.assertEqual(crash['prewarm_admission_windows'][0]['demand'], 4)
        self.assertEqual(crash['replay_window_average_ms']['descriptor_sets']['p50'], 2.87)
        self.assertEqual(crash['adpf_cpu_estimate_wall_ratio_gpu_unknown']['count'], 0)
        self.assertEqual(crash['display']['real']['accepted_to_display_ms']['p50'], 10)
        self.assertEqual(crash['display']['real']['replay_joined'], 1)
        self.assertEqual(crash['display']['real']['matched_replay_cpu_ms']['p50'], 7)
        self.assertIn('runtime Git SHA', crash['missing_evidence'])
        self.assertIn('source frame table correlated with this log segment', active['missing_evidence'])
        self.assertIsNone(active['crash'])
        self.assertEqual(active['display']['real']['replay_joined'], 0)

    def test_mixed_archive_does_not_infer_log_identity_from_frame_table(self):
        import io
        import zipfile

        data = io.BytesIO()
        with zipfile.ZipFile(data, 'w') as archive:
            archive.writestr('captures/a/scaling_frames.tsv',
                             '# runtime_git_commit=recorded\nticket\n1\n')
            archive.writestr('logs/log.prev.txt', '[dm] historical session\n')
        with zipfile.ZipFile(data) as archive:
            table, log = tr.archive_report(archive)
        self.assertEqual(table['metadata']['runtime_git_commit'], 'recorded')
        self.assertIsNone(log['identity']['runtime Git SHA'])
        self.assertIn('source cadence and queue residency for this log segment', log['missing_evidence'])
        self.assertIn('source frame table correlated with this log segment', log['missing_evidence'])

    def test_wsi_acquire_and_pace_records_remain_distinct(self):
        blob = (
            '[dm] [vk] [perf] PRESENT_ACQUIRE_REJECT source=3 kind=real attempts=2 elapsed_ns=60000000 result=2\n'
            '[dm] [vk] [perf] PACE_REBASE source=4 id=10 kind=real reason=deadline grid_ns=20000000 '
            'earliest_ns=24000000 desired_ns=32000000 dependency_ns=3000000 refresh_ns=8000000 wsi_result=0 compose_ns=900000 compose_measured=1\n'
            '[dm] [vk] [perf] PACE_REBASE source=5 id=11 kind=generated reason=horizon grid_ns=88000000 '
            'earliest_ns=24000000 desired_ns=0 dependency_ns=0 refresh_ns=8000000 wsi_result=-1000000000\n'
            '[dm] [vk] [driver] selected Vulkan device: one\n'
            '[dm] [vk] [driver] selected Vulkan device: two\n'
        ).encode()
        report = tr.log_report(blob, True)
        self.assertIsNone(report['identity']['Vulkan driver'])
        schedule = report['present_schedule']
        self.assertEqual(schedule['acquire_rejections'][0]['elapsed_ms']['p50'], 60)
        self.assertEqual(schedule['acquire_rejections'][0]['attempts'], 2)
        generated, real = schedule['pacing_rebases']
        self.assertEqual(generated['wsi_result'], -1000000000)
        self.assertEqual(generated['earliest_minus_grid_ms']['p50'], -64)
        self.assertEqual(real['estimated_dependency_ms']['p50'], 3)
        self.assertEqual(real['compose_allowance_ms']['p50'], .9)
        self.assertEqual(real['compose_measurement_used'], {'known': 1, 'count': 1})
        self.assertEqual(generated['compose_measurement_used']['known'], 0)
        self.assertEqual(report['display']['real']['records'], 0)

    def test_actual_serial_pattern_and_unknowns(self):
        rows = [
            dict(ticket='24646', fg_submission_serial='0', fg_timing_serial='0',
                 fg_total_ms='0.000', fg_reason='explicit base cadence protection',
                 reconstruction_timing_ticket='24644', reconstruction_gpu_ms='1.182',
                 source_w='1920', source_h='1080', actual_reconstruction_w='1920',
                 actual_reconstruction_h='1080', reconstruction_submitted='1', sharpness_applied='100'),
            dict(ticket='28371', fg_submission_serial='11440', fg_timing_serial='0',
                 fg_total_ms='0.000', fg_reason='history warmup'),
            dict(ticket='28374', fg_submission_serial='11443', fg_timing_serial='11440',
                 fg_timing_epoch='86', fg_timing_generated='0', fg_total_ms='0.251'),
        ]
        result = tr.retained_execution(rows)
        self.assertEqual(result['fg_submission_serials'], 2)
        self.assertEqual(result['fg_serial_matched'], 1)
        self.assertEqual(result['fg_submission_without_unique_timing'], 1)
        self.assertEqual(result['fg_reported_timing_ms']['p50'], .251)
        self.assertEqual(result['native_size_sharpened_rows'], 1)
        self.assertEqual(result['reconstruction_tickets_in_retained_window'], 0)
        # Duplicate identical publications count once; conflicts never become measurements.
        rows.append(dict(rows[-1], ticket='28375', fg_submission_serial='0'))
        self.assertEqual(tr.retained_execution(rows)['fg_reported_timing_serials'], 1)
        rows.append(dict(rows[-1], ticket='28376', fg_total_ms='99'))
        result = tr.retained_execution(rows)
        self.assertEqual(result['fg_conflicting_timing_serials'], 1)
        self.assertEqual(result['fg_serial_matched'], 0)
        self.assertIsNone(result['fg_reported_timing_ms']['p50'])

    def test_pool_reuse_record_versions_and_malformed(self):
        base = ('[dm] [vk] POOL_REUSE_WINDOW budget_bytes=100 hit=1 empty=2 size_miss=3 '
                'fence_blocked=4 admitted=5 budget_zero=6 entry_limit=7 capacity=8 evicted=9 '
                'created=1,2,3,4,5 destroyed=5,4,3,2,1 lazy_backed=0,1,0,1,0')
        new = base.replace('created=', 'pending_bytes=20 created=')
        lines = [base, new, base.replace('hit=1', 'hit=-1'),
                 new.replace('created=1,2,3,4,5', 'created=1,2'),
                 base + ' hit=1', base.replace('empty=2 ', ''),
                 base.replace('hit=1', 'hit=18446744073709551616')]
        # The partial final line cannot become a measured zero or malformed record.
        blob = ('\n'.join(lines) + '\n' + new).encode()
        report = tr.log_report(blob, True)['pool_reuse_observations']
        self.assertEqual(report['windows'], 2)
        self.assertEqual(report['malformed_windows'], 5)
        self.assertEqual(report['reason_totals']['fence_blocked'], 8)
        self.assertEqual(report['logical_chunk_counts']['created'], [2,4,6,8,10])
        self.assertEqual(report['pending_bytes']['count'], 1)
        self.assertEqual(report['pending_bytes']['p50'], 20)
        physical = new.replace('pending_bytes=20', 'pending_allocation_bytes=24 retained_allocation_bytes=80')
        combined = tr.pool_reuse_report([new, physical, physical + ' pending_bytes=20'])
        self.assertEqual(combined['windows'], 2)
        self.assertEqual(combined['malformed_windows'], 1)
        self.assertEqual(combined['pending_bytes']['p50'], 20)
        self.assertEqual(combined['pending_allocation_bytes']['p50'], 24)
        self.assertEqual(combined['retained_allocation_bytes']['p50'], 80)
        extended = physical + ' slab_allocation_bytes=200 ordinary_retirement_allocation_bytes=32'
        observations = tr.pool_reuse_report([physical, extended, physical + ' slab_allocation_bytes=200'])
        self.assertEqual(observations['windows'], 2)
        self.assertEqual(observations['malformed_windows'], 1)
        self.assertEqual(observations['slab_allocation_bytes']['count'], 1)
        self.assertEqual(observations['slab_allocation_bytes']['p50'], 200)
        self.assertEqual(observations['ordinary_retirement_allocation_bytes']['p50'], 32)
        historical = tr.log_report((base + '\n').encode(), True)['pool_reuse_observations']
        self.assertIsNone(historical['pending_bytes']['p50'])
        absent = tr.log_report(b'[dm] old runtime\n', True)['pool_reuse_observations']
        self.assertIsNone(absent['reason_totals'])
        self.assertEqual(absent['budget_bytes']['count'], 0)
