#!/usr/bin/env python3
"""Select complete compile units from exact sampled ELF function ownership.

STT_FILE groups are bound through their local abi_body_* root symbols, not
through adjacent addresses or caller guesses. Helper PCs charge the complete
owning unit; when old units split, all current descendants are conservatively
selected. No execution, performance or resident-memory claim follows.
"""
import argparse
import bisect
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import struct
from bundle_frontier_elf64 import load_symtab


def sha(path):
    with Path(path).open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def unit_members(report):
    if not report.get('complete') or report.get('errors'):
        raise ValueError('complete baseline compiler report required')
    by_name, by_root = {}, {}
    for row in report['objects']:
        name = row['source']
        if row['optimization'] not in ('-Oz', '-O1', '-O2') or [f for f in row['flags'] if re.fullmatch(r'-O[0123sz]', f)] != [row['optimization']]:
            raise ValueError('baseline optimization / flags mismatch')
        if not re.fullmatch(r'(?:group_[0-9]{6}_[0-9]{3}|pgo_[0-9a-f]{16}|bundle_table)\.c', name):
            raise ValueError('invalid unit name')
        if name in by_name:
            raise ValueError('duplicate unit')
        roots = tuple(int(t, 16) for t in row['targets'])
        by_name[name] = roots
        for root in roots:
            if root in by_root:
                raise ValueError('duplicate root')
            by_root[root] = name
    if [n for n, roots in by_name.items() if not roots] != ['bundle_table.c']:
        raise ValueError('exact table unit required')
    return by_name, by_root


def elf_owners(path, report):
    """Return function extents and units, independently authenticating file roots."""
    members, root_unit = unit_members(report)
    f, sections, symbols, strings = load_symtab(path)
    files, globals_, current = [], [], None
    try:
        for i in range(0, len(symbols), 24):
            n, info, other, section, addr, size = struct.unpack_from('<IBBHQQ', symbols, i)
            name = strings[n:strings.index(b'\0', n)].decode()
            kind, binding = info & 15, info >> 4
            if kind == 4:
                current = dict(name=name, roots=set(), functions=[])
                files.append(current)
            elif binding == 0 and current is not None:
                match = re.fullmatch(r'abi_body_([0-9a-f]{16})', name)
                if match:
                    current['roots'].add(int(match[1], 16))
                if kind == 2 and section and size:
                    current['functions'].append((addr, addr + size, name))
            elif kind == 2 and section and size:
                globals_.append((addr, addr + size, name))
    finally:
        f.close()
    extents = []
    seen = set()
    for file in files:
        roots = file['roots']
        if not roots:
            continue
        units = {root_unit[t] for t in roots}
        if len(units) != 1:
            raise ValueError('ELF file crosses declared baseline units')
        unit = units.pop()
        if roots != set(members[unit]) or unit in seen:
            raise ValueError('ELF file roots differ from baseline report')
        seen.add(unit)
        extents += [(a, b, unit, name) for a, b, name in file['functions']]
    if seen != {n for n, roots in members.items() if roots}:
        raise ValueError('ELF file root closure incomplete')
    for a, b, name in globals_:
        match = re.fullmatch(r'(?:se_f_|se_body_entry_body_|se_body_abi_body_)([0-9a-f]+)', name)
        if match and int(match[1], 16) in root_unit:
            extents.append((a, b, root_unit[int(match[1], 16)], name))
        elif name in ('se_body_bundle_lookup64', 'se_body_bundle_manifest64'):
            extents.append((a, b, 'bundle_table.c', name))
    extents.sort()
    # Different units must never alias: attribution would be ambiguous.
    furthest = None
    for cur in extents:
        if furthest and cur[0] < furthest[1] and cur[2] != furthest[2]:
            raise ValueError('ambiguous overlapping unit function extents')
        if furthest is None or cur[1] > furthest[1]:
            furthest = cur
    return extents, members


def select(reports, current_report, threshold=90):
    if not 0 < threshold <= 100 or not reports:
        raise ValueError('threshold/reports')
    current_members, current_root_unit = unit_members(current_report)
    selected = {o['source'] for o in current_report['objects'] if o['optimization'] == '-O2'}
    phases = []
    for phase, data, elf, baseline in reports:
        if data['elf_sha256']['libse64bodybundle.so'] != sha(elf):
            raise ValueError('sampled ELF hash mismatch')
        extents, old_members = elf_owners(elf, baseline)
        starts = [e[0] for e in extents]
        periods = Counter()
        unknown = 0
        bundle_total = data['dso_periods']['libse64bodybundle.so']
        if sum(row['period'] for row in data['rows'] if row['dso'] == 'libse64bodybundle.so') != bundle_total:
            raise ValueError('incomplete bundle rows')
        for row in data['rows']:
            if row['dso'] != 'libse64bodybundle.so':
                continue
            pc = int(row['pc'], 16)
            i = bisect.bisect_right(starts, pc) - 1
            if i < 0 or pc >= extents[i][1]:
                unknown += row['period']
            else:
                periods[extents[i][2]] += row['period']
        chosen = []
        covered = 0
        for unit, weight in sorted(periods.items(), key=lambda p: (-p[1], p[0])):
            chosen.append(unit)
            covered += weight
            if covered * 100 >= threshold * bundle_total:
                break
        if covered * 100 < threshold * bundle_total:
            raise ValueError('attributed periods cannot meet bundle threshold')
        for unit in chosen:
            if not old_members[unit]:
                selected.add('bundle_table.c')
            for root in old_members[unit]:
                if root not in current_root_unit:
                    raise ValueError('old unit member absent from current report')
                selected.add(current_root_unit[root])
        phases.append(dict(phase=phase, perf_sha256=data['perf_sha256'], elf_sha256=sha(elf),
                           bundle_period=bundle_total, attributed_period=sum(periods.values()),
                           unattributed_period=unknown, selected_old_units=chosen,
                           selected_old_unit_period=covered,
                           selected_bundle_percent=100 * covered / bundle_total,
                           weights=dict(periods)))
    return dict(format=1, profile='arm64-hot-units', threshold_bundle_percent=threshold,
                units=sorted(selected), phase_reports=phases,
                baseline_O2_retained=True, partition_policy='exact baseline memberships retained',
                hot_optimization='-O2', cold_policy='retain baseline flags and optimization',
                scope='Complete owning compile units, including local helpers. No callchain attribution, throughput, FPS, RSS or execution-coverage claim.')


def pinned_groups(src, entries, report, groupdir, selected):
    members, roots = unit_members(report)
    if set(roots) != {int(e['target'], 16) for e in entries} or not selected <= set(members):
        raise ValueError('manifest/selected unit closure mismatch')
    groupdir.mkdir(parents=True, exist_ok=True)
    groups, policies = [], {}
    for row in sorted(report['objects'], key=lambda r:r['source']):
        name = row['source']
        targets = list(members[name])
        if targets:
            path = groupdir / name
            path.write_text(''.join(f'#include "body_{t:016x}.c"\n' for t in targets))
            size = sum((src / f'body_{t:016x}.c').stat().st_size for t in targets)
        else:
            path = src / name
            size = path.stat().st_size
        groups.append((path, targets, size))
        policies[name] = dict(unit=name, hot=name in selected,
                              optimization='-O2' if name in selected else row['optimization'],
                              baseline_flags=row['flags'])
    return groups, policies


def validate_invocation_flags(flags, baseline):
    def normalize(items):
        return [Path(f).name if i and items[i-1] == '-include' and f.endswith('/compact_boundary64.h') else f for i, f in enumerate(items)]
    if normalize(flags) != normalize(baseline):
        raise ValueError('hot-unit invocation must retain baseline flags')


def unit_inline_exclusions(path, policies, mode):
    """Read an explicit --unit-inline-exclude profile and validate it against the pinned units.

    The profile is a build-time cost decision only: it names complete compile units that keep their
    baseline `-fno-inline-functions` although they are sampled-hot, so that one pathological TU cannot
    dominate the ARM64 wall clock.  Unknown / cold / duplicate names fail closed.
    """
    if mode != 'hot':
        raise ValueError('--unit-inline-exclude requires --unit-inline hot')
    data = json.loads(Path(path).read_text())
    if data.get('format') != 1 or not isinstance(data.get('units'), list):
        raise ValueError('invalid unit-inline exclusion profile')
    names = data['units']
    if len(set(names)) != len(names):
        raise ValueError('duplicate excluded unit')
    for name in names:
        if name not in policies:
            raise ValueError('excluded unit is not a pinned compile unit: ' + str(name))
        if not policies[name]['hot']:
            raise ValueError('excluded unit is not sampled-hot: ' + str(name))
        if '-fno-inline-functions' not in policies[name]['baseline_flags']:
            raise ValueError('excluded unit already inlines in the baseline: ' + str(name))
    return frozenset(names)


def group_flags(flags, policy, inline_units=None, excluded=frozenset()):
    # Start from authenticated baseline flags, preserving all inline/FP/TLS/
    # lookup rules. The compiler location of the compact forced header can move.
    output = list(policy['baseline_flags'])
    for i, flag in enumerate(output):
        if re.fullmatch(r'-O[0123sz]', flag):
            output[i] = policy['optimization']
        elif i and output[i-1] == '-include' and flag.endswith('/compact_boundary64.h'):
            output[i] = str(Path(__file__).with_name('compact_boundary64.h').resolve())
    excluded = excluded or frozenset()
    if policy.get('unit') is not None and policy['unit'] in excluded:
        # Explicit cost exception: keep the baseline outlined unit (still -O2 for hot units).
        return output
    if inline_units == 'all' or (inline_units == 'hot' and policy['hot']):
        # CODEGEN12 (--unit-inline hot|all): the sampled-hot units (or, with 'all', every unit) keep every
        # other baseline flag but let the
        # compiler inline the small runtime helpers (se_reg/se_put/se_lane/se_cond/ALU flag helpers,
        # window/epoch fast paths). Cold units stay outlined (-Oz size policy). Semantics are compiler
        # inlining only: the source text, ABI and FP contraction rules are untouched.
        output = [f for f in output if f != '-fno-inline-functions']
    return output


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--current-report', required=True)
    p.add_argument('--phase', action='append', required=True, help='NAME,REPORT,ELF,COMPILE_REPORT')
    p.add_argument('--output', required=True)
    p.add_argument('--threshold', type=int, default=90)
    p.add_argument('--order-profile', help='retain an existing priority root list')
    a = p.parse_args()
    reports=[]
    for raw in a.phase:
        phase, report, elf, baseline = raw.split(',')
        reports.append((phase, json.loads(Path(report).read_text()), Path(elf), json.loads(Path(baseline).read_text())))
    result = select(reports, json.loads(Path(a.current_report).read_text()), a.threshold)
    if a.order_profile:
        from bundle_layout64 import read_profile
        roots = set(unit_members(json.loads(Path(a.current_report).read_text()))[1])
        result['targets'] = [hex(t) for t in read_profile(a.order_profile, roots)]
        result['order_profile_sha256'] = sha(a.order_profile)
    else:
        result['targets'] = []
    result['baseline_report_sha256'] = sha(a.current_report)
    result['manifest_sha256'] = json.loads(Path(a.current_report).read_text())['manifest_sha256']
    Path(a.output).write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps(dict(units=len(result['units']), phases=[dict(phase=r['phase'], bundle_percent=r['selected_bundle_percent'], unknown=r['unattributed_period']) for r in result['phase_reports'] ])))

if __name__ == '__main__':
    main()
