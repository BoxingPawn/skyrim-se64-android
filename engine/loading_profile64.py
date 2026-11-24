"""Rank captured turn-profile samples by category, function, body and thread.

Shares use delivered samples while a thread holds the guest turn. They are not
CPU utilization or process wall time. No guest image or memory is read; module
symbol tables are resolved by prof_symbolize against exact captured binaries.
"""
import argparse
from collections import Counter
import functools
import hashlib
import json
from pathlib import Path
import re

import prof_symbolize as p


def install_module_cache():
    """Reuse immutable symbol tables across thread and minute sections."""
    p.Elf = functools.lru_cache(maxsize=None)(p.Elf)
    candidates = p.module_candidates

    @functools.lru_cache(maxsize=None)
    def cached(*args):
        return tuple(candidates(*args))

    p.module_candidates = lambda *args: iter(cached(*args))


def section(rows, run, mods, bodies, driver, base, module_root):
    flat, idle, categories, idle_categories, guest, held_tid, idle_tid, _ = p.symbolize_new(
        run, mods, bodies, rows, driver, {'child-local-driver'}, base, module_root)
    total = sum(flat.values())

    def ranked(counter):
        return [{'name': name, 'samples': n, 'held_percent': 100 * n / max(1, total)}
                for name, n in counter.most_common(40)]

    imports = Counter({name: n for name, n in flat.items() if p.classify(name) == 'imports'})
    helpers = Counter({name: n for name, n in flat.items()
                       if p.classify(name) in ('runtime_helpers', 'body_lookup_loader')})
    return {
        'held_samples': total, 'idle_samples': sum(idle.values()),
        'category_ranked': ranked(categories), 'individual_top40': ranked(flat),
        'body_top40': ranked(guest), 'helper_top40': ranked(helpers),
        'import_top40': ranked(imports), 'category_samples': dict(categories),
        'idle_category_samples': dict(idle_categories),
        'per_host_tid_held': dict(held_tid), 'per_host_tid_idle': dict(idle_tid),
    }


def import_calls(lines, thunk_path):
    names = {}
    if thunk_path:
        for line in thunk_path.read_text().splitlines():
            fields = line.split()
            if len(fields) >= 3:
                names[int(fields[0], 16)] = fields[1] + '!' + fields[2]
    calls = Counter()
    for line in lines:
        match = re.match(r'^perf_import_thunk rank=\d+ target=(0x[0-9a-f]+) calls=(\d+) ', line)
        if match:
            calls[int(match[1], 16)] += int(match[2])
    # Counters print the top 40 per snapshot: accumulated counts are a lower
    # bound for imports omitted in any window, rather than complete totals.
    return [{'target': hex(target), 'name': names.get(target, 'unmapped thunk'),
             'observed_calls_lower_bound': n} for target, n in calls.most_common(40)]


def analyze(run, base, module_root, driver_path=None, thunks=None):
    lines = (run / 'driver.log').read_text(errors='replace').splitlines()
    mods, bodies, samples, lost = p.parse_new(lines)
    driver_path = driver_path or base / 'child-local-driver'
    driver = p.Elf(driver_path)
    mappings = {int(m[1]): int(m[2]) for line in lines
                if (m := re.match(r'^loadprof_thread host=(\d+) guest=(\d+)$', line))}

    def summarize(rows):
        return section(rows, run, mods, bodies, driver, base, module_root)

    result = {
        'run': str(run), 'driver_path': str(driver_path),
        'driver_sha256': hashlib.sha256(driver_path.read_bytes()).hexdigest(),
        'sample_period_nominal_ms': 2, 'lost_samples': lost,
        'sampling': 'delivered wall-clock signal samples; shares are not CPU or wall utilization',
        'perf_available': False,
        'limitations': ['PC-only self samples cannot attribute helper time to its callers',
                        'inlined imports may appear in dispatch rather than their import name',
                        'missing guest-id records remain null',
                        'unresolved library offsets remain unknown',
                        'snapshot top-40 import call counts are lower bounds, global across threads'],
        'all': summarize(samples), 'threads': {}, 'windows': {},
        'global_import_calls_top40': import_calls(lines, thunks),
        'unparsed_profile_lines': sum(line.startswith('prof_agg ') for line in lines) - len(samples),
    }
    for tid in sorted({sample[1] for sample in samples}):
        result['threads'][str(tid)] = {
            'guest_id': mappings.get(tid),
            **summarize([sample for sample in samples if sample[1] == tid])}
    assert sum(t['held_samples'] for t in result['threads'].values()) == result['all']['held_samples']
    assert sum(t['idle_samples'] for t in result['threads'].values()) == result['all']['idle_samples']
    if samples:
        first = min(sample[0] for sample in samples)
        result['first_flush_monotonic_ms'] = first
        # The strict checkpoint precedes the first flush in these runs. Remove
        # that entire initial aggregate when inspecting the sustained phase.
        result['after_first_flush'] = summarize([s for s in samples if s[0] > first])
        for minute in sorted({(s[0] - first) // 60000 for s in samples}):
            result['windows'][str(minute)] = summarize(
                [s for s in samples if (s[0] - first) // 60000 == minute])
    return result


def render(result):
    out = ['# Isolated HOST loading profile', result['run'],
           f"Lost samples: {result['lost_samples']}. Shares use held samples; nominal period 2 ms.",
           *result['limitations']]
    sections = [('all', result['all'])]
    if 'after_first_flush' in result:
        sections.append(('after first flush', result['after_first_flush']))
    sections += [(f"host tid {tid}, guest {s['guest_id']}", s)
                 for tid, s in result['threads'].items()]
    sections += [(f'minute window {minute}', s) for minute, s in result['windows'].items()]
    for label, data in sections:
        out += ['', label, f"held={data['held_samples']}, idle={data['idle_samples']}"]
        for title, key in [('Categories', 'category_ranked'), ('Individual functions', 'individual_top40'),
                           ('Runtime helpers', 'helper_top40'), ('Import functions', 'import_top40'),
                           ('Lifted bodies', 'body_top40')]:
            out += ['', title + ' (up to 40)', '', '| Name | Samples | Held % |', '|---|---:|---:|']
            out += [f"| {r['name']} | {r['samples']} | {r['held_percent']:.3f} |" for r in data[key]]
    out += ['', 'Global observed import calls (lower bounds)', '', '| Target | Import | Calls |', '|---|---|---:|']
    out += [f"| {r['target']} | {r['name']} | {r['observed_calls_lower_bound']} |"
            for r in result['global_import_calls_top40']]
    return '\n'.join(out) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    parser.add_argument('--private-base', type=Path, required=True)
    parser.add_argument('--module-root', type=Path)
    parser.add_argument('--driver', type=Path, help='exact driver binary used by this run')
    parser.add_argument('--thunks', type=Path, help='public thunk address/name table')
    parser.add_argument('--output', type=Path, required=True, help='output stem (.json and .md)')
    args = parser.parse_args()
    install_module_cache()
    result = analyze(args.run, args.private_base, args.module_root, args.driver, args.thunks)
    args.output.with_suffix('.json').write_text(json.dumps(result, indent=2) + '\n')
    args.output.with_suffix('.md').write_text(render(result))
    print(json.dumps({'run': str(args.run), 'held': result['all']['held_samples'],
                      'lost': result['lost_samples'], 'threads': len(result['threads'])}))


if __name__ == '__main__':
    main()
