#!/usr/bin/env python3
"""Hot-root profile selection from sampled body weights (se64-glm-hotset2, C6).

Pure selection policy over per-root sampled weights and direct body->body callee edges:

  greedy_threshold(weights, threshold)   descending-weight greedy until the selected roots
                                         hold >= threshold percent of the total weight (the same
                                         policy class as hot_units64.select's unit threshold);
  callee_closure(roots, edges, allowed)  transitive closure over exact direct call edges, restricted
                                         to admissible roots (never a root outside the bundle);
  build_profile(old, groups, edges, allowed, excluded, threshold)  keeps every shipped hot root in
                                         its original order, appends each evidence group's greedy
                                         selection (descending weight) and then the closure of the
                                         additions.

No execution, performance or coverage claim: weights are sampled cpu-clock periods.
The emitted JSON is a bundle_layout64.read_profile format-1 root profile."""
import json


def greedy_threshold(weights, threshold):
    """Descending-weight greedy selection covering >= threshold percent of the total weight."""
    if not 0 < threshold <= 100:
        raise ValueError('threshold')
    total = sum(weights.values())
    out, cum = [], 0
    for t, w in sorted(weights.items(), key=lambda kv: (-kv[1], kv[0])):
        out.append(t)
        cum += w
        if total and 100.0 * cum >= threshold * total:
            break
    if total and 100.0 * cum < threshold * total:
        raise ValueError('weights cannot meet threshold')
    return out


def callee_closure(roots, edges, allowed, excluded=frozenset()):
    """Transitive direct-callee closure of `roots`; only admissible, not-yet-present roots enter."""
    seen, frontier, out = set(roots), list(roots), []
    while frontier:
        nxt = []
        for t in frontier:
            for callee in edges.get(t, ()):
                if callee in allowed and callee not in seen and callee not in excluded:
                    seen.add(callee)
                    out.append(callee)
                    nxt.append(callee)
        frontier = nxt
    return out


def build_profile(old, groups, edges, allowed, excluded=frozenset(), threshold=90.0):
    """old: ordered shipped roots; groups: {name: {root: weight}} sampled evidence groups."""
    added = []
    per_group = {}
    for name in sorted(groups):
        weights = {t: w for t, w in groups[name].items() if t in allowed and t not in set(old) and t not in excluded}
        sel = greedy_threshold(weights, threshold)
        per_group[name] = sel
        added += sel
    if len(set(added)) != len(added):
        raise ValueError('evidence groups overlap')
    clo = callee_closure(added, edges, allowed, excluded=set(old) | set(excluded))
    ordered = list(old) + sorted(added, key=lambda t: (-sum(g.get(t, 0) for g in groups.values()), t)) + sorted(clo)
    if len(set(ordered)) != len(ordered):
        raise ValueError('duplicate root in profile')
    bad = [t for t in ordered if t not in allowed]
    if bad:
        raise ValueError('root outside the bundle manifest: %r' % bad[:3])
    return ordered, per_group, clo


def main():
    import argparse
    from pathlib import Path
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--old-profile', required=True, help='shipped hot-root profile (format 1)')
    p.add_argument('--weights', action='append', required=True, help='NAME=JSON {hexroot: ns}')
    p.add_argument('--edges', required=True, help='JSON {hexroot: [hexroot,...]} direct callees')
    p.add_argument('--allowed', required=True, help='JSON list of admissible hex roots (bundle manifest)')
    p.add_argument('--excluded', help='JSON list of hex roots never added (e.g. fail-closed stubs)')
    p.add_argument('--threshold', type=float, default=90.0)
    p.add_argument('--output', required=True)
    a = p.parse_args()
    old = [int(x, 16) for x in json.loads(Path(a.old_profile).read_text())['targets']]
    groups = {}
    for raw in a.weights:
        name, path = raw.split('=', 1)
        groups[name] = {int(k, 16): v for k, v in json.loads(Path(path).read_text()).items()}
    edges = {int(k, 16): [int(x, 16) for x in v] for k, v in json.loads(Path(a.edges).read_text()).items()}
    allowed = {int(x, 16) for x in json.loads(Path(a.allowed).read_text())}
    excluded = {int(x, 16) for x in json.loads(Path(a.excluded).read_text())} if a.excluded else frozenset()
    ordered, per_group, clo = build_profile(old, groups, edges, allowed, excluded, a.threshold)
    Path(a.output).write_text(json.dumps({
        'format': 1, 'targets': [hex(t) for t in ordered],
        'policy': {'kept_roots': len(old), 'groups': {k: len(v) for k, v in per_group.items()},
                   'threshold_percent': a.threshold, 'closure_added': len(clo)}}, indent=1) + '\n')
    print(json.dumps({'targets': len(ordered), 'groups': {k: len(v) for k, v in per_group.items()}, 'closure': len(clo)}))


if __name__ == '__main__':
    main()
