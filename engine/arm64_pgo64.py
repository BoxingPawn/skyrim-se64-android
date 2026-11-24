#!/usr/bin/env python3
"""Reproducible *sample-guided* bundle profile, not instrumentation PGO.

Only directly named guest-body leaf samples select roots. Shared helper/linker
PCs cannot identify callers and are deliberately excluded from gain estimates.
No original instructions/assets, native ELF bytes, or private paths are emitted.
"""
from __future__ import annotations
import argparse
from collections import Counter
from fractions import Fraction
import hashlib
import json
from pathlib import Path
import re

DEFAULT_PROFILE = Path(__file__).with_name('arm64-pgo-input44.json')


def priority_order(selected, baseline):
    """Place sampled roots first; retain relative order of remaining old hints."""
    return list(dict.fromkeys(list(selected) + list(baseline)))


def sha(path):
    with Path(path).open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def select(reports, manifest, limit=384):
    """Equal phase weighting; stable numeric-address tie break; no guessed PCs."""
    if limit <= 0 or not reports:
        raise ValueError('positive selection limit and phase reports required')
    roots = {int(e['target'], 16) for e in manifest['entries']}
    if len(roots) != manifest['count']:
        raise ValueError('manifest count / duplicate roots')
    scores = Counter()
    phases = []
    per_phase = []
    for phase, value, source_hash in reports:
        if any(p['phase'] == phase for p in phases):
            raise ValueError('duplicate phase')
        if not value.get('exact_raw_period_coalescing') or value.get('raw_period_sum', 0) <= 0:
            raise ValueError('exact unfiltered raw-period report required')
        counts = Counter()
        bundle_share = Fraction(0)
        total = Fraction(0)
        for row in value['rows']:
            weight = (Fraction(row['period'], value['raw_period_sum']) * 100
                      if 'period' in row else Fraction(str(row['percent'])))
            if weight < 0:
                raise ValueError('negative period')
            total += weight
            if row['dso'] != 'libse64bodybundle.so':
                continue
            bundle_share += weight
            match = re.fullmatch(r'se_f_([0-9a-f]+)', row['symbol'])
            if match:
                target = int(match[1], 16)
                if target not in roots:
                    raise ValueError('sampled body absent from manifest')
                counts[target] += weight
        if abs(float(total) - 100) > 1e-7:
            raise ValueError('filtered/incomplete raw-period report')
        scores.update(counts)
        per_phase.append(counts)
        phases.append(dict(phase=phase, report_sha256=source_hash,
                           raw_period_sum=value['raw_period_sum'],
                           bundle_cpu_percent=float(bundle_share),
                           directly_named_body_cpu_percent=float(sum(counts.values())),
                           directly_named_bodies=len(counts)))
    ordered = sorted(scores, key=lambda t: (-scores[t], t))[:limit]
    for phase, counts in zip(phases, per_phase):
        phase['selected_direct_cpu_percent'] = float(sum(counts[t] for t in ordered))
    return dict(format=1, profile='arm64-pgo', targets=[hex(t) for t in ordered],
                selection='equal-weight phase direct se_f_* leaf periods; numeric-address ties',
                phase_reports=phases,
                weights=[dict(target=hex(t), mean_direct_cpu_percent=float(scores[t]/len(phases)))
                         for t in ordered],
                hot_optimization='2', cold_policy='retain authenticated baseline group -O1/-Oz',
                register_spans='selected roots only; all original fallback labels retained',
                boundary_source_limit=131072,
                scope='Leaf PC samples only. Helpers/TLS/linker have no caller attribution. '
                      'No execution coverage, wall-time, ARM throughput or FPS claim.')


def pinned_groups(src, entries, report, groupdir, hot):
    """Retain old memberships; isolate hot bodies without splitting x87 TLS.

    Original x87 state is TU-local. A group containing it stays intact, including
    cold members. Every other hot body gets its own TU; the residual cold group
    keeps its relative order and declared original optimization.
    """
    if not report.get('complete') or report.get('errors'):
        raise ValueError('incomplete baseline compiler report')
    expected = {int(e['target'], 16) for e in entries}
    seen = set()
    groups, profiles = [], {}
    groupdir.mkdir(parents=True, exist_ok=True)
    objects = sorted(report['objects'], key=lambda o: o['source'])
    if len({o['source'] for o in objects}) != len(objects):
        raise ValueError('duplicate baseline group name')
    tables = [o for o in objects if not o['targets']]
    if len(tables) != 1 or tables[0]['source'] != 'bundle_table.c':
        raise ValueError('exactly one baseline table required')
    for row in objects:
        if not row['targets']:
            profiles['bundle_table.c'] = dict(hot=False, optimization=row['optimization'])
            continue
        if not re.fullmatch(r'group_[0-9]{6}_[0-9]{3}\.c', row['source']):
            raise ValueError('invalid baseline group name')
        targets = [int(t, 16) for t in row['targets']]
        if len(set(targets)) != len(targets) or any(t in seen or t not in expected for t in targets):
            raise ValueError('duplicate or unknown baseline group member')
        seen.update(targets)
        x87 = any('#include "x87_64.h"' in (src/f'body_{t:016x}.c').read_text()
                  for t in targets)
        selected = [t for t in targets if t in hot]
        parts = [(row['source'], targets, bool(selected))] if x87 or not selected else [
            (row['source'], [t for t in targets if t not in hot], False)] + [
            (f'pgo_{t:016x}.c', [t], True) for t in selected]
        for name, members, enabled in parts:
            if not members:
                continue
            path = groupdir/name
            path.write_text(''.join(f'#include "body_{t:016x}.c"\n' for t in members))
            size = sum((src/f'body_{t:016x}.c').stat().st_size for t in members)
            groups.append((path, members, size))
            profiles[name] = dict(hot=enabled, optimization='-O2' if enabled else row['optimization'],
                                  x87_group=x87, source_bytes=size,
                                  spill_targets=[hex(t) for t in members if enabled and t not in hot])
    if seen != expected or not hot <= seen:
        raise ValueError('baseline groups / current manifest / hot targets differ')
    groups.append((src/'bundle_table.c', [], (src/'bundle_table.c').stat().st_size))
    return groups, profiles


def group_flags(flags, policy, boundary_limit):
    optimization = policy['optimization']
    if optimization not in ('-O1', '-Oz', '-O2'):
        raise ValueError('unsupported pinned group optimization')
    output = [optimization if re.fullmatch(r'-O[0123sz]', f) else f for f in flags]
    if policy['hot']:
        output = [f for f in output if f != '-fno-inline-functions']
        output += ['-fno-semantic-interposition']
        # Keep expanded descriptor hits on small hot units only. Compact shared
        # scheduler boundaries already contain the recognized-identity fast gate.
        if policy['source_bytes'] <= boundary_limit:
            output += ['-DSE64_FAST_REGION_HIT64=1']
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', required=True)
    parser.add_argument('--phase-report', action='append', required=True, help='PHASE=private-symbolized.json')
    parser.add_argument('--limit', type=int, default=384)
    parser.add_argument('--output', required=True)
    args = parser.parse_args()
    reports=[]
    for item in args.phase_report:
        phase, path = item.split('=', 1)
        reports.append((phase, json.loads(Path(path).read_text()), sha(path)))
    profile=select(reports, json.loads(Path(args.manifest).read_text()), args.limit)
    profile['manifest_sha256']=sha(args.manifest)
    Path(args.output).write_text(json.dumps(profile, indent=2)+'\n')
    print(json.dumps(dict(targets=len(profile['targets']), phases=profile['phase_reports'])))


if __name__ == '__main__':
    main()
