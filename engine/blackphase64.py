#!/usr/bin/env python3
"""Bounded, streaming diagnostic summaries; counters are observations, not coverage.

No device access or guest writes. Watchdog snapshots are racy; repeated step
changes support progress but an unchanged sample does not prove a deadlock.
D3D11 and Present timing counters can overlap and must never be added.
"""
import argparse
from collections import Counter
import json
import re

TIMING = re.compile(r'd3d11_timing presents=(\d+) wall_ms=(\d+) d3d11_ms=(\d+) present_ms=(\d+)')
WATCH = re.compile(r'watch (main|child) idx=(\d+) id=(\d+) steps=(\d+) rip=(0x[0-9a-f]+)')
FIELDS = ('presents', 'wall_ms', 'd3d11_ms', 'present_ms')


def timing_delta(first, last):
    d = {k: last[k] - first[k] for k in FIELDS}
    if any(n < 0 for n in d.values()) or d['wall_ms'] <= 0:
        raise ValueError('counter reset or nonpositive elapsed time: separate runs')
    d['presents_per_minute'] = d['presents'] * 60000 / d['wall_ms']
    d['d3d11_wall_fraction'] = d['d3d11_ms'] / d['wall_ms']
    d['present_wall_fraction'] = d['present_ms'] / d['wall_ms']
    return d


def analyze(lines, start_present=0, end_present=None):
    first = last = None
    threads = {}
    count = Counter()
    active = start_present == 0
    for line in lines:
        m = TIMING.search(line)
        if m:
            row = dict(zip(FIELDS, map(int, m.groups())))
            active = row['presents'] >= start_present and (end_present is None or row['presents'] <= end_present)
            if active:
                first = first or row
                last = row
        if not active:
            continue
        m = WATCH.search(line)
        if m:
            who, idx, tid, steps, pc = m.groups()
            key = f'{who}:{idx}:{tid}'
            rec = threads.setdefault(key, {'samples': 0, 'first_steps': int(steps),
                                          'last_steps': int(steps), 'step_changes': 0, 'pc_counts': Counter()})
            if rec['samples'] and int(steps) != rec['last_steps']:
                rec['step_changes'] += 1
            rec['samples'] += 1
            rec['last_steps'] = int(steps)
            rec['pc_counts'][pc] += 1
        if 'original_file_result operation=2 result=0x1' in line and 'status=0' in line:
            count['logged_successful_reads'] += 1
        if 'LastError=87' in line:
            count['last_error_87_lines'] += 1
        if 'original_XAudio27_call' in line:
            count['audio_call_lines'] += 1
    return {'first_timing': first, 'last_timing': last,
            'timing_delta': timing_delta(first, last) if first and last and first != last else None,
            'threads': threads, 'counts': dict(count),
            'limits': 'Racy guest snapshots; no concurrent oracle, deadlock verdict, source-byte equality or coverage claim. Timing fields may overlap.'}


def proc_stat(line):
    """Linux stat's comm may contain spaces and parentheses; use its final )."""
    end = line.rfind(')')
    if end < 0:
        raise ValueError('missing comm terminator')
    pid = int(line.split(' ', 1)[0])
    f = line[end + 1:].split()
    if len(f) < 20:
        raise ValueError('short stat')
    return {'pid': pid, 'state': f[0], 'minor_faults': int(f[7]),
            'major_faults': int(f[9]), 'cpu_ticks': int(f[11]) + int(f[12]), 'start_ticks': int(f[19])}


def main():
    a = argparse.ArgumentParser(description=__doc__)
    a.add_argument('log')
    a.add_argument('--start-present', type=int, default=0)
    a.add_argument('--end-present', type=int)
    a.add_argument('--output')
    p = a.parse_args()
    with open(p.log, errors='replace') as stream:
        result = analyze(stream, p.start_present, p.end_present)
    s = json.dumps(result, indent=2) + '\n'
    if p.output:
        with open(p.output, 'w') as out:
            out.write(s)
        print(json.dumps({'output': p.output, 'timing_delta': result['timing_delta'], 'threads': len(result['threads'])}))
    else:
        print(s, end='')


if __name__ == '__main__':
    main()
