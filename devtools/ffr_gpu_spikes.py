"""Join opt-in GPU_SOURCE_SPIKE reports to their retained replay source rows."""
import argparse
import csv
import json
import math
import re
import zipfile

IDENTITY = re.compile(r'\[identity\] runtime_git_commit=(\S+) runtime_elf_build_id=(\S+)')
HEADER = re.compile(
    r'GPU_SOURCE_SPIKE source=(\d+) guest_first=(\d+) guest_last=(\d+) '
    r'replay_ms=(-?\d+\.\d+) timed_sum_ms=(\d+\.\d+) timed_passes=(\d+) '
    r'submissions=(\d+) untimed_submits=(\d+) query_limit_submits=(\d+):\s*(.*)$')
PASS = re.compile(r'#(\d+) (\d+\.\d+) ms \(([^()]*)\);')
CONTEXT = ('lifecycle_epoch', 'docked_at_enqueue', 'requested_upscaler', 'mode',
           'guest_w', 'guest_h', 'final_source_w', 'final_source_h', 'output_w', 'output_h',
           'generated_accepted', 'present_accepted', 'sharpness_requested', 'fg_reason')
# Do not compute intervals across configuration or lifecycle transitions. FG
# admission outcomes are observations, not configuration fields.
INTERVAL_KEYS = CONTEXT[:-4] + ('sharpness_requested', 'fg_period_ms', 'fg_requested_flow',
                                'latched_pct', 'min_pct', 'max_pct', 'supersampling',
                                'configured_output_short_edge', 'swapchain_w', 'swapchain_h')


def analyze(path):
    with zipfile.ZipFile(path) as archive:
        lines = archive.read('metadata/scaling_frames.tsv').decode('utf-8').splitlines()
        log = archive.read('logs/log.txt').decode('utf-8', errors='replace')
    meta = dict(line[2:].split('=', 1) for line in lines if line.startswith('# ') and '=' in line)
    identity = (meta.get('runtime_git_commit'), meta.get('runtime_elf_build_id'))
    # Do not use log.prev files: source tickets restart at each process launch.
    # A concatenated or missing current log identity is ambiguous as well.
    if not all(identity) or IDENTITY.findall(log) != [identity]:
        raise ValueError('missing, ambiguous or mismatched runtime identity')
    reader = csv.DictReader((line for line in lines if not line.startswith('#')), delimiter='\t')
    if not set(CONTEXT + ('ticket', 'source_monotonic_us')).issubset(reader.fieldnames or []):
        raise ValueError('missing required source fields')
    rows = {}
    for row in reader:
        ticket = int(row['ticket'])
        if ticket <= 0 or ticket in rows:
            raise ValueError('invalid or duplicate source ticket')
        rows[ticket] = row
    spikes = {}
    for line in log.splitlines():
        if 'GPU_SOURCE_SPIKE ' not in line:
            continue
        match = HEADER.search(line)
        if not match:
            raise ValueError('malformed spike report')
        source, guest_first, guest_last = map(int, match.group(1, 2, 3))
        replay, timed_sum = map(float, match.group(4, 5))
        count, submits, untimed, limited = map(int, match.group(6, 7, 8, 9))
        tail = match.group(10)
        passes = [{'ordinal': int(m[1]), 'ms': float(m[2]),
                   'kind': 'dispatch' if m[3].startswith('dispatch ') else 'render',
                   'description': m[3]} for m in PASS.finditer(tail)]
        if (source <= 0 or not submits or untimed > submits or limited > submits or
                not math.isfinite(replay) or not math.isfinite(timed_sum) or
                (replay < 0 and replay != -1) or len(passes) > min(count, 6) or
                any(not math.isfinite(p['ms']) for p in passes) or PASS.sub('', tail).strip()):
            raise ValueError('malformed spike report')
        if source in spikes:
            raise ValueError('duplicate spike source ticket')
        row, previous = rows.get(source), rows.get(source-1)
        interval = None
        if row and previous and all(row.get(k) == previous.get(k) for k in INTERVAL_KEYS):
            elapsed = int(row['source_monotonic_us']) - int(previous['source_monotonic_us'])
            if elapsed > 0:
                interval = elapsed / 1000
        spikes[source] = {'source': source, 'guest_first': guest_first, 'guest_last': guest_last,
                          'replay_ms': replay if replay >= 0 else None, 'timed_sum_ms': timed_sum,
                          'timed_passes': count, 'submissions': submits, 'untimed_submits': untimed,
                          'query_limit_submits': limited, 'complete_timing': replay >= 0 and not untimed and not limited,
                          'frame_interval_ms': interval, 'context': {k: row[k] for k in CONTEXT} if row else None,
                          'passes': passes}
    return {'status': 'reports_available' if spikes else 'no_spike_reports',
            'identity': {k: meta.get(k) for k in ('runtime_git_commit', 'runtime_elf_build_id',
                                                  'vulkan_driver_id', 'vulkan_driver_version')},
            'retained_sources': len(rows), 'matched_reports': sum(s['context'] is not None for s in spikes.values()),
            'note': 'Spike-only diagnostic; absence is not zero GPU cost. Pass spans may overlap. '
                    'Complete timing means no reported missing/limited submissions, not exclusive GPU time. '
                    'Interval is elapsed source cadence, not GPU duration.',
            'spikes': sorted(spikes.values(), key=lambda s: s['source'])}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture')
    args = parser.parse_args()
    try:
        result = analyze(args.capture)
    except (OSError, ValueError, KeyError, TypeError, zipfile.BadZipFile) as exc:
        parser.exit(2, f'INVALID EVIDENCE: {exc}\n')
    print(json.dumps(result, indent=2, allow_nan=False))


if __name__ == '__main__':
    main()
