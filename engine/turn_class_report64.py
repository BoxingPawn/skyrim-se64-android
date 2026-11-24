#!/usr/bin/env python3
"""Summarize preserved phase counters by independently captured guest identity.

Input: phase summary produced by postyesperf, plus its same-run thread-classes
snapshot. Never label a native import wait as runnable guest-turn contention.
"""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path


def report(phase, identities):
    identity = {}
    for row in identities:
        key = (row['guest'], row['native_tid'])
        if key in identity:
            raise ValueError('ambiguous guest/native identity')
        identity[key] = row
    groups = defaultdict(lambda: dict(threads=0, guest_cpu_s=0., import_cpu_s=0.,
                                     turn_wait_s=0., import_wall_s=0.,
                                     thread_observed_s=0., live_thread_exposure_s=0., tids=[]))
    for row in phase['rows']:
        item = identity.get((row['guest'], row['tid']))
        if not row['guest']:
            name = 'main'
        elif item and item.get('vtable_name'):
            name = item['vtable_name']
        elif item:
            name = 'unclassified start ' + item['start']
        else:
            name = 'unclassified identity'
        if row['seconds'] < 0 or any(v < 0 for v in row['wall_ns'].values()):
            raise ValueError('negative counter interval')
        out = groups[name]
        out['threads'] += 1
        out['tids'].append(row['tid'])
        out['thread_observed_s'] += row['seconds']
        out['live_thread_exposure_s'] += max(0., row['seconds'] - row['wall_ns'].get('done', 0)/1e9)
        out['turn_wait_s'] += row['wall_ns']['turn'] / 1e9
        out['import_wall_s'] += row['wall_ns']['import'] / 1e9
        if row['cpu_available']:
            out['guest_cpu_s'] += row['cpu_ns']['guest'] / 1e9
            out['import_cpu_s'] += row['cpu_ns']['import'] / 1e9
        else:
            out.setdefault('cpu_unavailable_tids', []).append(row['tid'])
    classes = []
    for name, out in groups.items():
        out['class'] = name
        exposure = out['live_thread_exposure_s']
        out['turn_wait_exposure_fraction'] = out['turn_wait_s'] / exposure if exposure else None
        classes.append(out)
    return dict(phase=phase['phase'], classes=sorted(classes, key=lambda r: -r['guest_cpu_s']),
                total_guest_cpu_s=sum(r['guest_cpu_s'] for r in classes),
                total_turn_wait_s=sum(r['turn_wait_s'] for r in classes),
                limitations=[
                    'Historical diagnostic run, not a new Helgen or Android measurement.',
                    'Turn wait means queued for the guest gate; host scheduling delay is included.',
                    'Import wall includes parked events/Sleep/native waits; it is not runnable guest demand.',
                    'Thread sums are aggregate seconds, not elapsed process time or achievable speedup.',
                    'Asynchronous counter endpoints and instrumentation overhead remain in the evidence.',
                    'Unclassified start groups are not asserted to be named engine thread classes.'])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('phase', type=Path)
    p.add_argument('identities', type=Path)
    p.add_argument('--output', type=Path, required=True)
    args = p.parse_args()
    out = report(json.loads(args.phase.read_text()), json.loads(args.identities.read_text()))
    out['source_sha256'] = {str(f): hashlib.sha256(f.read_bytes()).hexdigest()
                            for f in (args.phase, args.identities)}
    args.output.write_text(json.dumps(out, indent=2) + '\n')
    print(json.dumps({k: out[k] for k in ('phase', 'total_guest_cpu_s', 'total_turn_wait_s')}))


if __name__ == '__main__':
    main()
