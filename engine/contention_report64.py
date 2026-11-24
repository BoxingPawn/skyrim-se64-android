#!/usr/bin/env python3
"""Aggregate the independent 100 ms /proc and in-process diagnostic streams."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path

PHASES = ['guest', 'turn_wait', 'body_resolve', 'compile_wait', 'import', 'done']


def proc_report(rows):
    tasks = defaultdict(list)
    runnable = Counter()
    for row in rows:
        runnable[sum(t['state'] == 'R' for t in row['tasks'])] += 1
        for task in row['tasks']:
            tasks[(task['tid'], task['start_ticks'])].append((row['monotonic_s'], task))
    result = []
    for (tid, start), samples in tasks.items():
        first_s, first = samples[0]
        last_s, last = samples[-1]
        wall = last_s - first_s
        cpu = last['user_s'] + last['system_s'] - first['user_s'] - first['system_s']
        states = Counter(t['state'] for _, t in samples)
        waits = Counter(t['wchan'] for _, t in samples)
        sched_delta = None
        try:
            sched_delta = (int(last['schedstat'].split()[1]) - int(first['schedstat'].split()[1]))/1e9
        except (TypeError, ValueError, IndexError):
            pass
        result.append(dict(tid=tid, start_ticks=start, observed_wall_s=wall,
                           cpu_s=cpu, cpu_fraction=cpu/wall if wall else None,
                           scheduler_wait_s=sched_delta, states=dict(states),
                           wchan=dict(waits), syscall_unavailable_samples=sum(t['syscall'] is None for _, t in samples)))
    return dict(threads=sorted(result, key=lambda r: -r['cpu_s']),
                runnable_threads_histogram=dict(sorted(runnable.items())), samples=len(rows),
                limitation='Runnable host tasks include Vulkan/provider threads; no guest-turn identity inferred from wchan.')


def internal_report(rows):
    tasks = defaultdict(list)
    for row in rows:
        tasks[row['tid']].append(row)
    threads = []
    for tid, values in tasks.items():
        first, last = values[0], values[-1]
        wall = {p: (last['wall_ns'][i]-first['wall_ns'][i])/1e9 for i, p in enumerate(PHASES)}
        cpu = {p: (last['cpu_ns'][i]-first['cpu_ns'][i])/1e9 for i, p in enumerate(PHASES)}
        occupancy = Counter((row['phase'], row['held']) for row in values)
        imports = Counter(str(row['target']) for row in values if row['phase'] == PHASES.index('import'))
        threads.append(dict(tid=tid, guest=last['guest'], parallel=last['parallel'],
                            wall_s=wall, cpu_s=cpu,
                            phase_held_samples=[dict(phase=PHASES[p],held=h,samples=n) for (p,h),n in sorted(occupancy.items())],
                            import_target_samples=dict(imports)))
    times = defaultdict(list)
    for row in rows:
        times[row['ns']].append(row)
    held = Counter(sum(r['held'] for r in values) for values in times.values())
    return dict(threads=threads, held_threads_histogram=dict(sorted(held.items())),
                limitation='Sampled phase scopes include native provider waits; wall time in import is not native mutex contention. CPU clocks may become unavailable after thread exit.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stream', type=Path)
    parser.add_argument('--kind', choices=['proc', 'internal'], required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    rows = [json.loads(line) for line in args.stream.read_text().splitlines()]
    result = proc_report(rows) if args.kind == 'proc' else internal_report(rows)
    args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(dict(threads=len(result['threads']),output=str(args.output))))


if __name__ == '__main__':
    main()
