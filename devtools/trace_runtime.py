#!/usr/bin/env python3
"""Summarize retained source-frame diagnostics and runtime logs; never infer hardware acceptance.

Queue retirement is CPU-side, accepted output is not actual display, and legacy
recent GPU timings are not source-matched. Missing fields stay unknown.
"""
import argparse
import csv
import json
import math
import re
import statistics
import struct
import zipfile
from collections import defaultdict
from pathlib import PurePosixPath


def value(row, key, cast=int):
    try:
        x = cast(row.get(key, ''))
        return x if math.isfinite(x) else None
    except (ValueError, TypeError, OverflowError):
        return None


def distribution(values):
    values = sorted(values)
    n = len(values)
    return {'count': n, 'p50': statistics.median(values) if n else None,
            'p95': values[math.ceil(.95*n)-1] if n else None,
            'p99': values[math.ceil(.99*n)-1] if n else None,
            'max': values[-1] if n else None}


def counts(values):
    values = [v for v in values if v is not None]
    return {'known': len(values), 'count': sum(values)}


def duration(row, start, end):
    a, b = value(row, start), value(row, end)
    return (b-a)/1e6 if a and b and b >= a else None


def clock(row):
    for key, scale in [('queue_source_ns', 1), ('source_enqueue_ns', 1), ('source_monotonic_us', 1000)]:
        n = value(row, key)
        if n and n > 0:
            return key, n*scale
    return None, None


def workload(row):
    return tuple(row.get(k, '') for k in ('docked_at_enqueue', 'mode', 'requested_upscaler',
                 'source_w', 'source_h', 'output_w', 'output_h', 'fg_period_ms'))


def summarize(rows):
    intervals, enqueue, queue, retire, work = [], [], [], [], []
    real, generated, planned, temporal = [], [], [], []
    generated_rejections = {}
    known_generated_sources = 0
    previous = None
    for r in rows:
        t = value(r, 'ticket')
        if t is None or t <= 0 or previous and t <= value(previous, 'ticket'):
            raise ValueError('invalid or non-increasing source ticket')
        if previous and t == value(previous, 'ticket')+1 and workload(r) == workload(previous):
            flags = value(r, 'source_reset_flags') or 0
            # A long source interval is evidence, not a reason to hide it.
            # Only the explicit STALL bit (128) is allowed across a reset.
            if not flags & ~128 and r.get('lifecycle_epoch') == previous.get('lifecycle_epoch'):
                k, a = clock(previous); k2, b = clock(r)
                if k == k2 and a and b and b > a:
                    intervals.append((b-a)/1e6)
        previous = r
        for dest, a, b in [(enqueue, 'queue_source_ns', 'queue_entry_ns'),
                           (queue, 'queue_entry_ns', 'queue_dequeue_ns'),
                           (retire, 'queue_source_ns', 'queue_cpu_retire_ns'),
                           (work, 'queue_work_begin_ns', 'queue_work_end_ns')]:
            d = duration(r, a, b)
            if d is not None:
                dest.append(d)
        real.append(value(r, 'present_accepted'))
        accepted = value(r, 'generated_accepted')
        generated.append(accepted)
        produced = value(r, 'generated_frames')
        reason = r.get('fg_present_reason')
        if produced is not None and accepted is not None and 0 <= accepted <= produced and reason not in (None, '', '-'):
            known_generated_sources += 1
            if accepted < produced:
                rejection = generated_rejections.setdefault(reason, {'sources': 0, 'skipped_after': 0})
                rejection['sources'] += 1
                # The output loop stops at its first rejection. Its remaining
                # generated images never make a presentation attempt.
                rejection['skipped_after'] += produced-accepted-1
        planned.append(value(r, 'fg_planned'))
        if r.get('requested_upscaler') == 'GSR 2':
            active = r.get('active_upscaler')
            temporal.append(int(active == 'GSR 2') if active else None)
    return {'rows': len(rows), 'source_interval_ms': distribution(intervals),
            'source_intervals_ge_50ms': sum(x >= 50 for x in intervals),
            'source_intervals_ge_1000ms': sum(x >= 1000 for x in intervals),
            'enqueue_wait_ms': distribution(enqueue), 'queue_wait_ms': distribution(queue),
            'cpu_retire_ms': distribution(retire), 'present_worker_ms': distribution(work),
            'present_accepted': counts(real), 'generated_accepted': counts(generated),
            'generated_planned': counts(planned), 'gsr2_active': counts(temporal),
            'generated_presentation_rejections': {
                'known_sources': known_generated_sources,
                'by_first_rejection': dict(sorted(generated_rejections.items())),
            }}


def retained_execution(rows):
    """Describe actual recorded identities; do not infer missing GPU work."""
    def histogram(key):
        result = defaultdict(int)
        for row in rows:
            if row.get(key):
                result[row[key]] += 1
        return dict(sorted(result.items()))

    def timings(identity, fields, cost):
        observations = defaultdict(set)
        for row in rows:
            ident = value(row, identity)
            ms = value(row, cost, float)
            if ident is not None and ident > 0 and ms is not None and ms >= 0:
                observations[ident].add((tuple(row.get(k, '') for k in fields), ms))
        valid = {ident: next(iter(samples)) for ident, samples in observations.items()
                 if len(samples) == 1}
        return valid, len(observations) - len(valid)

    submissions = defaultdict(list)
    for row in rows:
        serial = value(row, 'fg_submission_serial')
        if serial is not None and serial > 0:
            submissions[serial].append(row)
    fg, fg_conflicts = timings('fg_timing_serial', ('fg_timing_epoch', 'fg_timing_scale',
        'fg_timing_w', 'fg_timing_h', 'fg_timing_generated'), 'fg_total_ms')
    recon, recon_conflicts = timings('reconstruction_timing_ticket', ('timing_backend',
        'timing_iw', 'timing_ih', 'timing_ow', 'timing_oh', 'timing_generation',
        'timing_history_epoch'), 'reconstruction_gpu_ms')
    matched_fg = {serial: sample for serial, sample in fg.items()
                  if len(submissions.get(serial, ())) == 1}
    tickets = {value(row, 'ticket') for row in rows}
    native_sharp = 0
    for row in rows:
        iw, ih, ow, oh = (value(row, k) for k in ('source_w', 'source_h',
            'actual_reconstruction_w', 'actual_reconstruction_h'))
        if (iw and ih and (iw, ih) == (ow, oh) and
                value(row, 'reconstruction_submitted') == 1 and
                (value(row, 'sharpness_applied') or 0) > 0):
            native_sharp += 1
    return {
        'fg_reason_counts': histogram('fg_reason'),
        'fg_governor_status_counts': histogram('fg_governor_status'),
        'fg_submission_serials': len(submissions),
        'fg_ambiguous_submission_serials': sum(len(v) != 1 for v in submissions.values()),
        'fg_reported_timing_serials': len(fg),
        'fg_conflicting_timing_serials': fg_conflicts,
        'fg_serial_matched': len(matched_fg),
        'fg_submission_without_unique_timing': len(submissions) - len(matched_fg),
        'fg_reported_timing_ms': distribution([sample[1] for sample in matched_fg.values()]),
        'reconstruction_timing_tickets': len(recon),
        'reconstruction_conflicting_tickets': recon_conflicts,
        'reconstruction_tickets_in_retained_window': sum(t in tickets for t in recon),
        'reconstruction_reported_ms': distribution([sample[1] for sample in recon.values()]),
        'native_size_sharpened_rows': native_sharp,
        'limitations': ['Legacy FG timing is not the full executed-work ledger.',
                        'Serial joins do not establish display acceptance or graph compatibility.',
                        'Native-size sharpening is not evidence of upscaling.',
                        'Reported reconstruction spans may include sharpening; not standalone RCAS timing.'],
    }


def report(blob):
    lines = blob.decode('utf-8-sig').splitlines()
    metadata = dict(s[2:].split('=', 1) for s in lines if s.startswith('# ') and '=' in s)
    reader = csv.DictReader((s for s in lines if s and not s.startswith('#')), delimiter='\t')
    if 'ticket' not in (reader.fieldnames or []):
        raise ValueError('missing ticket column')
    rows = list(reader)
    if any(None in r or None in r.values() for r in rows):
        raise ValueError('malformed TSV row')
    overall = summarize(rows)
    groups = defaultdict(list)
    for r in rows:
        groups[workload(r)].append(r)
    return {'metadata': metadata, 'overall': overall,
            'retained_execution': retained_execution(rows),
            'workloads': [{'key': list(k), **summarize(v)} for k,v in sorted(groups.items())],
            'workload_key': ['docked', 'internal_scaling', 'requested_upscaler', 'source_w', 'source_h', 'output_w', 'output_h', 'fg_period_ms'],
            'limitations': ['Retained source rows only; not a full session.', 'Cadence excludes ticket gaps and explicit discontinuities, not ordinary long intervals.', 'Accepted presents and reported active upscalers are not proof of actual display or graphical correctness.', 'Queue CPU retirement is not GPU completion. Missing data is unknown.']}


LOG_MEMBER = re.compile(r'log(?:\.prev(?:\.[23])?)?\.txt(?:\.startup\.txt)?')
CRASH_TRACE_MEMBER = re.compile(r'crash_trace(?:\.prev(?:\.[23])?)?\.bin')
CRASH_TRACE_HEADER = struct.Struct('<8sQQQ')
CRASH_TRACE_RECORD = struct.Struct('<7Q')
CRASH_TRACE_CAPACITY = 512
CRASH_TRACE_EVENTS = {
    1: 'source_observed',
    2: 'source_cpu_retired',
    3: 'output_submitted',
    4: 'output_fence_observed_complete',
    5: 'wsi_result',
    6: 'displayed',
    7: 'recorder_wait_entered',
    8: 'replay_submitted',
    9: 'replay_fence_observed_complete',
    10: 'nvn_pool_initialized',
    11: 'nvn_pool_finalize_entered',
    12: 'nvn_pool_finalized',
}
LOG_TAIL_BYTES = 8 << 20
TRACE_LIMIT = 32 << 20
NUMBER = r'(\d+(?:\.\d+)?)'
DISPLAY_COUNTER = re.compile(
    r'display timing: (\d+) frames, (\d+) resyncs, (\d+) shown a vsync or more')
CRASH = re.compile(
    r'CRASH sig=(?P<signal>\d+) addr=(?P<address>\S+) pc=(?P<pc>\S+) '
    r'lr=(?P<lr>\S+) sp=(?P<sp>\S+) thread (?P<host_tid>0x[0-9a-fA-F]+)')
CRASH_THREAD = re.compile(r'CRASH_THREAD host_tid=(0x[0-9a-fA-F]+) guest_handle=(0x[0-9a-fA-F]+)$')
CRASH_TEXT = re.compile(
    r'CRASH_TEXT site=(pc|lr_minus_4) module=(\S+) build=(\S+) offset=(\S+) '
    r'start=(\S+) words=([0-9a-f]{8}(?:,[0-9a-f]{8}){0,7})$')
REPLAY = re.compile(
    r'REPLAY_CPU source=(\d+) elapsed_ns=(\d+) active_ns=(\d+) active_known=([01])$')
DISPLAY = re.compile(
    r'DISPLAY_FEEDBACK source=(\d+) id=(\d+) kind=(real|generated|redraw) '
    r'accepted_ns=(\d+) requested_ns=(\d+) desired_ns=(\d+) actual_ns=(\d+) '
    r'earliest_ns=(\d+) margin_ns=(\d+)$')
LONG_FRAME = re.compile(
    rf'whole frame {NUMBER} ms, submit\+present {NUMBER} ms, GPU {NUMBER} ms; '
    r'new pipelines (\d+) \+ shader libraries (\d+)')
POOL = re.compile(
    rf'memory pools in the last {NUMBER} s: (\d+) made '
    rf'\({NUMBER} MB, {NUMBER} ms; (\d+) in slab slots, (\d+) from kept buffers\), '
    rf'(\d+) dropped \({NUMBER} MB, {NUMBER} ms\)')
FINALIZE = re.compile(rf'finalize table\+lock {NUMBER} ms, guest mapping {NUMBER} ms')
FIRST_BACKING = re.compile(rf'(\d+) given their buffer at first use \({NUMBER} MB, {NUMBER} ms\)')
TEMPORAL = re.compile(
    rf'real frame (\d+), requested GSR 2, active ([^,]+), ([^,]+), GPU {NUMBER} ms '
    r'\(GSR 2 frame (\d+)\)')
REPLAY_WINDOW = re.compile(
    rf'replay {NUMBER} ms \(descriptor sets {NUMBER}, pipeline keys {NUMBER}\), '
    rf'queue submit {NUMBER} ms, uniform shadows {NUMBER} KB; GPU busy {NUMBER} ms')
GRAPHICS_DEMAND = re.compile(rf'graphics pipelines \(last 600\): (\d+) built on demand, {NUMBER} ms')
PREWARM_WINDOW = re.compile(
    r'PREWARM_ADMISSION source=(\d+) admitted=(\d+) active=(\d+) demand=(\d+) quiet=(\d+) stale=(\d+)$')
FLOW = re.compile(r'LSFG_FLOW_GRAPH (?:cold |warm )?activated (\d+)%')
ADPF = re.compile(r'ADPF_SOURCE source=(\d+) cpu_est_ns=(\d+) wall_ns=(\d+) '
                  r'gpu_span_ns=\d+ gpu_known=([01]) structured=([01])$')
ADPF_ACTIVE = re.compile(
    r'ADPF_SOURCE source=(\d+) cpu_active_ns=(-?\d+) wall_ns=(\d+) '
    r'gpu_span_ns=\d+ gpu_known=([01]) structured=([01]) cpu_complete=([01])$')
DRIVER = '[driver] selected Vulkan device: '
IDENTITY = {
    'runtime Git SHA': ('runtime_git_commit', r'[0-9a-fA-F]{40,64}'),
    'runtime ELF build ID': ('runtime_elf_build_id', r'[0-9a-fA-F]{8,128}'),
    'guest executable identity': ('guest_main_build_id', r'[0-9a-fA-F]{8,128}'),
    'shader compatibility version': ('shader_compatibility_version', r'[^\s,;]+'),
}


def summarize_display(outputs, replay):
    result = {}
    for kind in ('real', 'generated', 'redraw'):
        rows = outputs[kind]
        latency = [(actual - accepted) / 1e6 for _, accepted, _, actual in rows
                   if 0 < accepted <= actual]
        lateness = [(actual - requested) / 1e6 for _, _, requested, actual in rows
                    if requested and actual]
        joined = [replay[ticket] for ticket, *_ in rows
                  if ticket and replay.get(ticket) is not None]
        result[kind] = {
            'records': len(rows),
            'accepted_to_display_ms': distribution(latency),
            'actual_minus_requested_ms': distribution(lateness),
            'replay_joined': len(joined),
            'matched_replay_cpu_ms': distribution([cpu for _, cpu in joined if cpu is not None]),
        }
    return result


POOL_REUSE_REASONS = ('hit', 'empty', 'size_miss', 'fence_blocked', 'admitted',
                      'budget_zero', 'entry_limit', 'capacity', 'evicted')
POOL_REUSE_CLASSES = ('created', 'destroyed', 'lazy_backed')


def pool_reuse_report(lines):
    """Summarize complete busy-window records without inferring omitted windows."""
    required = {'budget_bytes', *POOL_REUSE_REASONS, *POOL_REUSE_CLASSES}
    extra_alloc = {'slab_allocation_bytes', 'ordinary_retirement_allocation_bytes'}
    allowed = required | {'pending_bytes', 'pending_allocation_bytes', 'retained_allocation_bytes'} | extra_alloc
    totals = dict.fromkeys(POOL_REUSE_REASONS, 0)
    classes = {key: [0] * 5 for key in POOL_REUSE_CLASSES}
    budgets, pending, pending_alloc, retained_alloc = [], [], [], []
    slab_alloc, ordinary_retirement_alloc = [], []
    malformed = 0

    def number(text):
        if not text.isascii() or not text.isdecimal() or len(text) > 20:
            raise ValueError('invalid unsigned counter')
        result = int(text)
        if result > (1 << 64) - 1:
            raise ValueError('counter overflow')
        return result

    for line in lines:
        _, marker, payload = line.partition('POOL_REUSE_WINDOW')
        if not marker:
            continue
        try:
            if not payload.startswith(' '):
                raise ValueError('missing record separator')
            fields = {}
            for token in payload.split():
                key, raw = token.split('=', 1)
                if key not in allowed or key in fields:
                    raise ValueError('unknown or duplicate field')
                if key in POOL_REUSE_CLASSES:
                    fields[key] = [number(item) for item in raw.split(',')]
                    if len(fields[key]) != 5:
                        raise ValueError('invalid logical chunk histogram')
                else:
                    fields[key] = number(raw)
            if not required.issubset(fields):
                raise ValueError('missing field')
            physical = {'pending_allocation_bytes', 'retained_allocation_bytes'} & fields.keys()
            if physical and (len(physical) != 2 or 'pending_bytes' in fields):
                raise ValueError('incomplete or mixed allocation charge schema')
            if extra_alloc & fields.keys() and (not physical or not extra_alloc.issubset(fields)):
                raise ValueError('incomplete pool backing charge schema')
        except ValueError:
            malformed += 1
            continue
        budgets.append(fields['budget_bytes'])
        if 'pending_bytes' in fields:
            pending.append(fields['pending_bytes'])
        if 'pending_allocation_bytes' in fields:
            pending_alloc.append(fields['pending_allocation_bytes'])
            retained_alloc.append(fields['retained_allocation_bytes'])
        if 'slab_allocation_bytes' in fields:
            slab_alloc.append(fields['slab_allocation_bytes'])
            ordinary_retirement_alloc.append(fields['ordinary_retirement_allocation_bytes'])
        for key in totals:
            totals[key] += fields[key]
        for key in classes:
            classes[key] = [a + b for a, b in zip(classes[key], fields[key])]
    return {
        'windows': len(budgets), 'malformed_windows': malformed,
        'reason_totals': totals if budgets else None,
        'logical_chunk_counts': classes if budgets else None,
        'logical_chunk_classes': ['<=256KiB', '256KiB-1MiB', '1-4MiB', '4-16MiB', '>16MiB'],
        'budget_bytes': distribution(budgets), 'pending_bytes': distribution(pending),
        'pending_allocation_bytes': distribution(pending_alloc),
        'retained_allocation_bytes': distribution(retained_alloc),
        'slab_allocation_bytes': distribution(slab_alloc),
        'ordinary_retirement_allocation_bytes': distribution(ordinary_retirement_alloc),
        'limitations': ['Busy-window records only; quiet windows are omitted.',
                        'Legacy pending_bytes is a logical charge; allocation_bytes fields use Vulkan reported allocationSize, not total physical residency.',
                        'Admission decisions in older records used logical sizes; newer records use Vulkan allocation size.',
                        'Decision counts and chunk histograms are independent, not per-allocation joins.',
                        'Slab totals count one import per slab; ordinary pending charges exclude retained-cache evictions.',
                        'Missing allocation observations are unknown.'],
    }


def summarize_display_delay(outputs):
    # WSI feedback, not measured GPU time. A requested hold can be normal
    # fractional cadence; neither a positive hold nor margin proves overload.
    result = {}
    for kind in ('real', 'generated', 'redraw'):
        rows = outputs[kind]
        ready, holds, residual, margins = [], [], [], []
        timed = untimed = positive = run = longest = invalid_margin = 0
        previous = None
        for source, ident, accepted, requested, desired, actual, earliest, margin in rows:
            if not (0 < accepted <= earliest <= actual and
                    requested == desired and requested <= actual):
                run, previous = 0, None
                continue
            ready.append((earliest - accepted) / 1e6)
            residual.append((actual - max(earliest, requested)) / 1e6)
            # Match the runtime FIFO evidence guard. RADV has emitted
            # wrapped unsigned values where the ready margin underflowed.
            margin_valid = margin <= 1_000_000_000
            if margin_valid:
                margins.append(margin / 1e6)
            else:
                invalid_margin += 1
            if requested:
                timed += 1
                holds.append(max(0, requested - earliest) / 1e6)
            else:
                untimed += 1
            evidence = requested > earliest and margin_valid and margin > 0
            if evidence:
                positive += 1
            # Do not bridge missing output IDs, generated frames, source gaps,
            # reordered feedback or unknown/untimed records. ID wraps at 32 bits.
            if kind == 'real' and source and evidence:
                adjacent = previous is not None and source == previous[0] + 1 and \
                    ident == (previous[1] + 1) % (1 << 32) and actual > previous[2]
                run = run + 1 if adjacent else 1
                longest = max(longest, run)
                previous = (source, ident, actual)
            else:
                run, previous = 0, None
        result[kind] = {
            'records': len(rows), 'valid_records': len(ready),
            'invalid_records': len(rows) - len(ready),
            'timed_records': timed, 'untimed_records': untimed,
            'accepted_to_earliest_ms': distribution(ready),
            'requested_hold_ms': distribution(holds),
            'after_eligible_ms': distribution(residual),
            'present_margin_ms': distribution(margins),
            'invalid_margin_records': invalid_margin,
            'positive_margin_hold_records': positive,
            'longest_adjacent_real_hold_run': longest if kind == 'real' else None,
        }
    return result


def present_schedule_report(lines):
    acquire = re.compile(r'\bPRESENT_ACQUIRE_REJECT source=([1-9][0-9]{0,19}) kind=(real|generated) '
                         r'attempts=([12]) elapsed_ns=([0-9]{1,20}) result=(-?[0-9]{1,10})$')
    rebase = re.compile(r'\bPACE_REBASE source=([1-9][0-9]{0,19}) id=([0-9]{1,20}) kind=(real|generated) '
                        r'reason=(deadline|horizon|optional-cutoff|source-discontinuity) grid_ns=([0-9]{1,20}) earliest_ns=([0-9]{1,20}) '
                        r'desired_ns=([0-9]{1,20}) dependency_ns=([0-9]{1,20}) refresh_ns=([0-9]{1,20}) wsi_result=(-?[0-9]{1,10})'
                        r'(?: compose_ns=([0-9]{1,20}) compose_measured=([01]))?$')
    rejects = defaultdict(list)
    reasons = defaultdict(list)
    display = defaultdict(list)
    intervals = []
    previous_display = None
    for line in lines:
        if match := acquire.search(line):
            _, kind, attempts, ns, result = match.groups()
            rejects[kind, int(result), int(attempts)].append(int(ns) / 1e6)
        elif match := rebase.search(line):
            _, _, kind, reason, grid, earliest, _, dependency, _, result, compose, measured = match.groups()
            reasons[kind, reason, int(result)].append(
                (int(earliest) - int(grid), int(dependency), int(compose) if compose is not None else None, measured))
        elif match := DISPLAY.search(line):
            source, ident, kind, *times = match.groups()
            row = tuple(map(int, (source, ident, *times)))
            display[kind].append(row)
            source, ident, accepted, _, _, actual, _, _ = row
            if not (0 <= ident < 1 << 32 and 0 < accepted <= actual):
                previous_display = None
                continue
            if previous_display is not None:
                old_source, old_id, old_actual = previous_display
                if source >= old_source and ident == (old_id + 1) % (1 << 32) and actual > old_actual:
                    intervals.append((actual - old_actual) / 1e6)
            previous_display = source, ident, actual
    return {
        'display_delay': summarize_display_delay(display),
        'display_intervals': {'ms': distribution(intervals),
                              'intervals_ge_50ms': sum(x >= 50 for x in intervals)},
        'acquire_rejections': [
            {'kind': kind, 'result': result, 'attempts': attempts, 'elapsed_ms': distribution(times)}
            for (kind, result, attempts), times in sorted(rejects.items())
        ],
        'pacing_rebases': [
            {'kind': kind, 'reason': reason, 'wsi_result': result,
             'earliest_minus_grid_ms': distribution([row[0] / 1e6 for row in times if reason in ('deadline', 'horizon')]),
             'estimated_dependency_ms': distribution([row[1] / 1e6 for row in times]),
             'compose_allowance_ms': distribution([row[2] / 1e6 for row in times if row[2] is not None]),
             'compose_measurement_used': counts([int(row[3]) if row[3] is not None else None for row in times])}
            for (kind, reason, result), times in sorted(reasons.items())
        ],
        'limitations': ['Retained event records only. Generated rejections and rebase records require capture.',
                        'Earliest candidate and dependency are estimates. Queue-present results do not prove display.',
                        'Display-delay decomposition uses only consistent, nonzero WSI feedback; requested holds can be intentional cadence.',
                        'After-eligible delay includes display quantization and other WSI delays; present margin is not GPU headroom.',
                        'Adjacent real hold runs are lower bounds in log order, not proof of sustained FPS loss.',
                        'Displayed intervals require adjacent output IDs in feedback order and may span real and generated images.'],
    }


def native_rcas_report(lines):
    event = re.compile(r'\bNATIVE_RCAS source=([1-9][0-9]{0,19}) path=(direct|staged) '
                       r'w=([0-9]{1,10}) h=([0-9]{1,10}) strength=([0-9]{1,3}) '
                       r'source_stage=([01]) alloc_attempts=([0-9]{1,10}) '
                       r'allocations=([0-9]{1,10}) spatial_bytes=([0-9]{1,20})$')
    records, invalid = 0, 0
    by_ticket = defaultdict(list)
    for line in lines:
        if ' NATIVE_RCAS ' not in line:
            continue
        records += 1
        match = event.search(line)
        if not match:
            invalid += 1
            continue
        ticket, path, *numbers = match.groups()
        w, h, strength, stage, attempts, allocations, resident = map(int, numbers)
        valid = (0 < w <= 0xffffffff and 0 < h <= 0xffffffff and
                 0 < strength <= 100 and allocations <= attempts and
                 (path != 'direct' or not stage))
        by_ticket[int(ticket)].append((path, w, h, strength, stage, attempts, allocations, resident) if valid else None)
        invalid += not valid
    rows = [samples[0] for samples in by_ticket.values() if len(samples) == 1 and samples[0] is not None]
    direct = [row for row in rows if row[0] == 'direct']
    staged = [row for row in rows if row[0] == 'staged']
    return {
        'records': records, 'invalid_records': invalid,
        'duplicate_tickets': sum(len(samples) > 1 for samples in by_ticket.values()),
        'valid_tickets': len(rows), 'direct_tickets': len(direct), 'staged_tickets': len(staged),
        'direct_fraction': len(direct) / len(rows) if rows else None,
        'identity_blits_avoided': len(direct) if rows else None,
        'logical_blit_payload_bytes_avoided': sum(4*r[1]*r[2] for r in direct) if rows else None,
        'staged_crop_isolation_tickets': sum(r[4] for r in staged),
        'allocation_attempts': sum(r[5] for r in rows), 'allocations': sum(r[6] for r in rows),
        'direct_spatial_bytes': distribution([r[7] for r in direct]),
        'staged_spatial_bytes': distribution([r[7] for r in staged]),
        'limitations': ['Only retained successful native-size presentation RCAS submissions; not all real frames.',
                        'Duplicate tickets excluded; clipped or missing capture records are not evidence of bypass.',
                        'Logical identity-blit payload is not measured GPU traffic or saved physical memory.',
                        'Spatial bytes are allocated image memory including cached images, excluding private temporal/FG allocations.'],
    }


def log_report(blob, head_clipped):
    tail_partial = not blob.endswith(b'\n')
    lines = blob.decode('utf-8', errors='replace').split('\n')[:-1]
    if head_clipped:
        # The export begins at a byte offset. Only recognize framed log records.
        lines = [line for line in lines if line.startswith('[dm] ')]
    identity_values = defaultdict(set)
    replay, outputs = {}, defaultdict(list)
    long_frames, pool_windows, temporal, flow, adpf_unknown = [], [], [], [], []
    adpf_active, adpf_partial, adpf_unmeasured = [], 0, 0
    replay_windows, graphics_demand, prewarm_windows = [], [], []
    crash = counter = last_replay_source = None
    drivers = set()

    for line in lines:
        if DRIVER in line:
            driver = line.split(DRIVER, 1)[1].split('; loader ', 1)[0]
            if driver:
                drivers.add(driver)
        if 'runtime_' in line or 'guest_main_build_id=' in line or 'shader_compatibility_version=' in line:
            for field, (key, pattern) in IDENTITY.items():
                match = re.search(rf'\b{key}=({pattern})(?=\s|$)', line)
                if match:
                    identity_values[field].add(match[1])
        if match := CRASH.search(line):
            crash = match.groupdict()
        if crash and (match := CRASH_THREAD.search(line)) and match[1] == crash['host_tid']:
            crash['guest_handle'] = match[2]
        if crash and (match := CRASH_TEXT.search(line)):
            crash.setdefault('guest_text', []).append({
                'site': match[1], 'module': match[2], 'build': match[3],
                'offset': match[4], 'start': match[5], 'words': match[6].split(','),
            })
        if match := DISPLAY_COUNTER.search(line):
            frames, resyncs, late = map(int, match.groups())
            counter = {'frames': frames, 'resyncs': resyncs, 'late_vsyncs': late,
                       'resync_fraction': resyncs / frames if frames else None}
        if match := REPLAY.search(line):
            ticket, elapsed, active, known = map(int, match.groups())
            if ticket:
                last_replay_source = ticket
                sample = (elapsed / 1e6, active / 1e6 if known else None)
                replay[ticket] = None if ticket in replay else sample
        if match := DISPLAY.search(line):
            ticket, _, kind, accepted, requested, _, actual, _, _ = match.groups()
            outputs[kind].append(tuple(map(int, (ticket, accepted, requested, actual))))
        if match := LONG_FRAME.search(line):
            whole, submit, gpu = map(float, match.groups()[:3])
            long_frames.append((whole, submit, gpu, match[4] == match[5] == '0'))
        if match := POOL.search(line):
            backing = FIRST_BACKING.search(line)
            finalize = FINALIZE.search(line)
            pool_windows.append({
                'seconds': float(match[1]), 'created': int(match[2]), 'created_mb': float(match[3]),
                'create_ms': float(match[4]), 'slab_reused': int(match[5]), 'retained_reused': int(match[6]),
                'destroyed': int(match[7]), 'destroyed_mb': float(match[8]), 'destroy_ms': float(match[9]),
                'first_backing_ms': float(backing[3]) if backing else None,
                'finalize_table_lock_ms': float(finalize[1]) if finalize else None,
                'finalize_guest_mapping_ms': float(finalize[2]) if finalize else None,
            })
        if match := TEMPORAL.search(line):
            temporal.append({'source': int(match[1]), 'effective': match[2], 'reason': match[3],
                             'gpu_ms': float(match[4]), 'measured_source': int(match[5])})
        if match := REPLAY_WINDOW.search(line):
            replay_windows.append(tuple(map(float, match.groups())))
        if match := GRAPHICS_DEMAND.search(line):
            graphics_demand.append((int(match[1]), float(match[2])))
        if match := PREWARM_WINDOW.search(line):
            prewarm_windows.append(dict(zip(('source', 'admitted', 'active', 'demand', 'quiet', 'stale'),
                                            map(int, match.groups()))))
        if match := FLOW.search(line):
            flow.append(int(match[1]))
        if (match := ADPF.search(line)) and match[4] == '0' and int(match[3]) > 0:
            adpf_unknown.append(int(match[2]) / int(match[3]))
        if match := ADPF_ACTIVE.search(line):
            cpu = int(match[2])
            if cpu < 0:
                adpf_unmeasured += 1
            else:
                adpf_active.append(cpu / 1e6)
                adpf_partial += match[6] == '0'

    identity = {}
    for field in IDENTITY:
        values = identity_values[field]
        identity[field] = next(iter(values)) if len(values) == 1 else None
    identity['Vulkan driver'] = next(iter(drivers)) if len(drivers) == 1 else None
    missing = [field for field, observed in identity.items() if observed is None]
    missing.extend(['source cadence and queue residency for this log segment',
                    'GPU submission and retirement correlation'])
    missing.append('source frame table correlated with this log segment')
    replay_samples = [sample for sample in replay.values() if sample is not None]
    return {
        'head_clipped': head_clipped, 'tail_partial_line': tail_partial,
        'identity': identity, 'missing_evidence': missing, 'crash': crash,
        'last_logged_replay_source': last_replay_source,
        'replay_sources': distribution([elapsed for elapsed, _ in replay_samples]),
        'display_counter': counter, 'display': summarize_display(outputs, replay),
        'present_schedule': present_schedule_report(lines),
        'native_rcas': native_rcas_report(lines),
        'logged_long_frames': {
            'whole_ms': distribution([row[0] for row in long_frames]),
            'submit_present_ms': distribution([row[1] for row in long_frames]),
            'gpu_ms': distribution([row[2] for row in long_frames]),
            'no_new_pipeline_or_library_ge_1000ms': sum(row[0] >= 1000 and row[3] for row in long_frames),
            'max_submit_present_without_new_pipeline_or_library_ms':
                max((row[1] for row in long_frames if row[3]), default=None),
        },
        'replay_window_average_ms': {
            name: distribution([row[i] for row in replay_windows])
            for i, name in ((0, 'replay'), (1, 'descriptor_sets'), (2, 'pipeline_keys'),
                            (3, 'queue_submit'), (5, 'gpu_busy'))
        },
        'graphics_demand': {
            'windows': len(graphics_demand), 'builds': sum(row[0] for row in graphics_demand),
            'create_ms': sum(row[1] for row in graphics_demand),
        },
        'prewarm_admission_windows': prewarm_windows,
        'memory_pool_windows': len(pool_windows),
        'pool_reuse_observations': pool_reuse_report(lines),
        'longest_pool_destruction': max(pool_windows, key=lambda row: row['destroy_ms'], default=None),
        'gsr2_timing_records': len(temporal),
        'slowest_gsr2_timing': max(temporal, key=lambda row: row['gpu_ms'], default=None),
        'flow_graph_activations_percent': flow,
        'adpf_cpu_estimate_wall_ratio_gpu_unknown': distribution(adpf_unknown),
        'adpf_active_cpu_ms': distribution(adpf_active),
        'adpf_partial_cpu_samples': adpf_partial,
        'adpf_unmeasured_cpu_samples': adpf_unmeasured,
        'limitations': ['Each rotated log and startup prefix is analyzed independently.',
                        'Logged long frames and temporal timings are selected observations.',
                        'Replay percentiles summarize retained 600-source window averages.',
                        'Prewarm counts are worker attempts, not individual pipeline misses.',
                        'Display feedback counts outputs, not source cadence.',
                        'A nearby guest thread dump does not identify the faulting guest thread.'],
    }


def crash_trace_report(blob):
    expected_bytes = CRASH_TRACE_HEADER.size + CRASH_TRACE_CAPACITY * CRASH_TRACE_RECORD.size
    if len(blob) != expected_bytes:
        raise ValueError('incorrect crash trace size')
    magic, capacity, record_bytes, start_ns = CRASH_TRACE_HEADER.unpack_from(blob)
    if (magic, capacity, record_bytes) != (b'DMTAIL01', CRASH_TRACE_CAPACITY, CRASH_TRACE_RECORD.size):
        raise ValueError('unrecognized crash trace format')

    records, incomplete = [], 0
    for slot, record in enumerate(CRASH_TRACE_RECORD.iter_unpack(blob[CRASH_TRACE_HEADER.size:])):
        sequence, kind, stamp, ticket, serial, detail, check = record
        if not sequence:
            continue
        if (sequence >> 63 or (sequence - 1) % capacity != slot
                or kind not in CRASH_TRACE_EVENTS
                or check != sequence ^ kind ^ stamp ^ ticket ^ serial ^ detail):
            incomplete += 1
            continue
        if kind == 5 and detail >> 63:
            detail -= 1 << 64
        records.append({'sequence': sequence, 'event': CRASH_TRACE_EVENTS[kind],
                        'timestamp_ns': stamp, 'source': ticket or None,
                        'serial': serial, 'detail': detail})
    records.sort(key=lambda record: record['sequence'])
    return {'kind': 'crash trace', 'start_monotonic_ns': start_ns,
            'incomplete_slots': incomplete, 'events': records,
            'limitations': ['Latest bounded events from one process, with possible gaps.',
                            'Record sequence is publication order. Event timestamps may precede it.',
                            'CPU-side source retirement is separate from GPU completion and display.',
                            'For pool events, serial identifies the guest object address, which can be reused.']}


def archive_report(archive):
    tables, logs, crash_traces = [], [], []
    for member in archive.infolist():
        name = PurePosixPath(member.filename).name
        if name == 'scaling_frames.tsv':
            tables.append(member)
        elif LOG_MEMBER.fullmatch(name):
            logs.append(member)
        elif CRASH_TRACE_MEMBER.fullmatch(name):
            crash_traces.append(member)
    result = []
    for member in tables:
        if member.file_size > TRACE_LIMIT:
            raise ValueError('oversized scaling frame table')
        result.append({'member': member.filename, **report(archive.read(member))})

    names = {member.filename for member in logs}
    log_entries = {}
    for member in logs:
        if member.file_size > TRACE_LIMIT:
            raise ValueError('oversized diagnostic log')
        startup = member.filename + '.startup.txt'
        head_clipped = startup in names or (
            not member.filename.endswith('.startup.txt') and member.file_size == LOG_TAIL_BYTES)
        entry = {'member': member.filename, 'kind': 'log',
                 **log_report(archive.read(member), head_clipped)}
        log_entries[member.filename] = entry
        result.append(entry)
    for name, entry in log_entries.items():
        startup = log_entries.get(name + '.startup.txt')
        if startup:
            # DiagnosticArchive exports these from the same open file. Use
            # startup evidence without merging ticketed event streams.
            entry['same_run_startup_member'] = startup['member']
            entry['startup_identity'] = startup['identity']
    for member in crash_traces:
        try:
            if member.file_size > 32 * 1024:
                raise ValueError('oversized crash trace')
            result.append({'member': member.filename, **crash_trace_report(archive.read(member))})
        except ValueError as error:
            result.append({'member': member.filename, 'kind': 'crash trace', 'error': str(error)})
    if not result:
        raise ValueError('no scaling_frames.tsv, crash traces or recognized runtime logs')
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('archive', help='render diagnostics ZIP')
    a = p.parse_args()
    try:
        with zipfile.ZipFile(a.archive) as archive:
            result = archive_report(archive)
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        p.error(str(error))
    print(json.dumps(result, indent=2, allow_nan=False))


if __name__ == '__main__':
    main()
