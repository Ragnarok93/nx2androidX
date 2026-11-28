#!/usr/bin/env python3
"""Summarize retained source-frame diagnostics; never infer hardware acceptance.

Queue retirement is CPU-side, accepted output is not actual display, and legacy
recent GPU timings are not source-matched. Missing fields stay unknown.
"""
import argparse
import csv
import json
import math
import statistics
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
        generated.append(value(r, 'generated_accepted'))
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
            'generated_planned': counts(planned), 'gsr2_active': counts(temporal)}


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
            'workloads': [{'key': list(k), **summarize(v)} for k,v in sorted(groups.items())],
            'workload_key': ['docked', 'internal_scaling', 'requested_upscaler', 'source_w', 'source_h', 'output_w', 'output_h', 'fg_period_ms'],
            'limitations': ['Retained source rows only; not a full session.', 'Cadence excludes ticket gaps and explicit discontinuities, not ordinary long intervals.', 'Accepted presents and reported active upscalers are not proof of actual display or graphical correctness.', 'Queue CPU retirement is not GPU completion. Missing data is unknown.']}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('archive', help='render diagnostics ZIP')
    a = p.parse_args()
    with zipfile.ZipFile(a.archive) as z:
        files = [i for i in z.infolist() if PurePosixPath(i.filename).name == 'scaling_frames.tsv']
        if not files:
            p.error('no scaling_frames.tsv')
        result = []
        for i in files:
            if i.file_size > 32*1024*1024:
                p.error('oversized scaling frame table')
            result.append({'member': i.filename, **report(z.read(i))})
    print(json.dumps(result, indent=2, allow_nan=False))


if __name__ == '__main__':
    main()
