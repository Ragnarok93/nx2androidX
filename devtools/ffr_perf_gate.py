"""Fail closed when matched, uninterrupted source-frame performance regresses."""
import argparse
import csv
import json
import math
import zipfile

SETTINGS = ('mode', 'min_pct', 'max_pct', 'latched_pct', 'docked_at_enqueue',
            'requested_upscaler', 'sharpness_requested', 'fg_period_ms',
            'configured_output_short_edge', 'supersampling', 'guest_w',
            'guest_h', 'output_w', 'output_h', 'swapchain_w', 'swapchain_h')
IDENTITY = ('runtime_git_commit', 'runtime_elf_build_id', 'vulkan_driver_id',
            'vulkan_driver_version')


def capture(path, minimum=600):
    with zipfile.ZipFile(path) as archive:
        lines = archive.read('metadata/scaling_frames.tsv').decode('utf-8').splitlines()
        meta = dict(line[2:].split('=', 1) for line in lines
                    if line.startswith('# ') and '=' in line)
        rows = list(csv.DictReader((line for line in lines if not line.startswith('#')), delimiter='\t'))
    if any(not meta.get(key) for key in IDENTITY):
        raise ValueError('missing runtime or driver identity')
    if len(rows) < minimum + 1:
        raise ValueError('insufficient source-frame intervals')
    settings = tuple(rows[0][key] for key in SETTINGS)
    epoch = rows[0]['lifecycle_epoch']
    times, tickets = [], []
    for row in rows:
        if tuple(row[key] for key in SETTINGS) != settings or row['lifecycle_epoch'] != epoch:
            raise ValueError('mixed settings or lifecycle epochs')
        if row['fg_reason'] != 'disabled' or int(row['generated_accepted']):
            raise ValueError('base performance gate requires frame generation disabled')
        if int(row['present_accepted']) != 1:
            raise ValueError('real-frame presentation rejected')
        times.append(int(row['source_monotonic_us']))
        tickets.append(int(row['ticket']))
    intervals = [b-a for a, b in zip(times, times[1:])]
    if min(intervals) <= 0 or any(b != a+1 for a, b in zip(tickets, tickets[1:])):
        raise ValueError('nonmonotonic time or missing source tickets')
    ranked = sorted(intervals)
    return {'identity': {key: meta[key] for key in IDENTITY},
            'settings': dict(zip(SETTINGS, settings)), 'intervals': len(intervals),
            'fps': 1_000_000 * len(intervals) / sum(intervals),
            'p95_us': ranked[math.ceil(len(ranked)*.95)-1],
            'p99_us': ranked[math.ceil(len(ranked)*.99)-1], 'max_us': ranked[-1]}


def compare(baseline, candidate):
    if baseline['settings'] != candidate['settings'] or any(
        baseline['identity'][key] != candidate['identity'][key] for key in IDENTITY[2:]
    ):
        raise ValueError('baseline and candidate settings or drivers differ')
    if baseline['intervals'] != candidate['intervals']:
        raise ValueError('baseline and candidate interval counts differ')
    if baseline['identity']['runtime_git_commit'] == candidate['identity']['runtime_git_commit']:
        raise ValueError('candidate runtime must differ from baseline')
    return (candidate['fps'] >= baseline['fps'] and all(
        candidate[key] <= baseline[key] for key in ('p95_us', 'p99_us', 'max_us')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline'); parser.add_argument('candidate')
    args = parser.parse_args()
    try:
        baseline, candidate = capture(args.baseline), capture(args.candidate)
        passed = compare(baseline, candidate)
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as exc:
        parser.exit(2, f'INVALID EVIDENCE: {exc}\n')
    print(json.dumps({'passed': passed, 'baseline': baseline, 'candidate': candidate}, indent=2))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
