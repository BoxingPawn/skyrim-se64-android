#!/usr/bin/env python3
"""Summarize passive travel snapshots; never attach to or modify a process.

Input is JSON/JSONL from a read-only observer. Positions and path nodes use
original game units. Body velocity retains its reported Havok units. A lack of
movement is an observation, never a package-completion or causality verdict.
"""
import argparse
import json
import math
from pathlib import Path


def vector(value, n=3):
    if not isinstance(value, (list, tuple)) or len(value) < n:
        raise ValueError('missing vector components')
    out = tuple(float(x) for x in value[:n])
    if not all(math.isfinite(x) for x in out):
        raise ValueError('nonfinite vector component')
    return out


def form(value):
    return int(value, 0) if isinstance(value, str) else int(value)


def distance(a, b):
    return math.sqrt(sum((x-y)**2 for x, y in zip(a, b)))


def sample(snapshot, actor_form, target_form):
    actors = snapshot.get('actors', [])
    by_form = {}
    for actor in actors:
        key = form(actor['form'])
        if key in by_form:
            raise ValueError('duplicate actor form in snapshot')
        by_form[key] = actor
    if actor_form not in by_form or target_form not in by_form:
        return {'utc': snapshot.get('utc'), 'available': False,
                'reason': 'actor or target absent'}
    actor, target = by_form[actor_form], by_form[target_form]
    pos, goal = vector(actor['position']), vector(target['position'])
    delta = tuple(y-x for x, y in zip(pos, goal))
    horizontal = math.hypot(*delta[:2])
    result = {'utc': snapshot.get('utc'), 'available': True,
              'position': list(pos), 'target': list(goal),
              'distance_3d': distance(pos, goal),
              'distance_xy': horizontal, 'stage': snapshot.get('stage'),
              'scene_phase': snapshot.get('scene_phase'),
              'timer_delta': snapshot.get('timer_delta'),
              'package_form': actor.get('package_form')}
    body = actor.get('rigid_body') or {}
    velocity = body.get('linear_velocity_original_230')
    if velocity is not None:
        vel = vector(velocity)
        result['body_velocity_xy'] = math.hypot(*vel[:2])
        result['body_velocity_toward_target_xy'] = (
            sum(v*d for v, d in zip(vel[:2], delta[:2]))/horizontal
            if horizontal else None)
    points = actor.get('path_points') or {}
    if 'xyz' in points:
        nodes = [vector(p) for p in points['xyz']]
        if points.get('count') != len(nodes):
            raise ValueError('path point count disagrees with payload')
        result['path_node_count'] = len(nodes)
        result['path_length'] = sum(distance(a, b) for a, b in zip(nodes, nodes[1:]))
        if nodes:
            result['path_end_distance_to_target'] = distance(nodes[-1], goal)
    result['followers'] = [
        {k: agent[k] for k in ('name', 'state118', 'progress100') if k in agent}
        for agent in actor.get('path_agents', []) if agent is not None
        and agent.get('name') == '.?AVMovementAgentPathFollowerStandard@@']
    return result


def summarize(snapshots, actor_form, target_form):
    rows = [sample(s, actor_form, target_form) for s in snapshots]
    valid = [r for r in rows if r['available']]
    out = {'actor_form': hex(actor_form), 'target_form': hex(target_form),
           'snapshots': len(rows), 'available': len(valid), 'samples': rows,
           'scope': 'passive racy observations; no causal or completion inference'}
    if valid:
        # Do not join different native processes/runs into a displacement claim.
        identities = {(s.get('run'), s.get('native_pid'), s.get('process_start_ticks'))
                      for s, r in zip(snapshots, rows) if r['available']}
        if len(identities) > 1:
            out['continuity'] = 'different observed run/process identities'
            return out
        out['continuity'] = ('observed identity stable' if any(
            value is not None for value in next(iter(identities))) else
            'identity absent; displacement describes supplied sequence only')
        out['distance_reduction'] = valid[0]['distance_3d']-valid[-1]['distance_3d']
        out['net_displacement'] = distance(valid[0]['position'], valid[-1]['position'])
        out['sampled_polyline_length'] = sum(distance(a['position'], b['position'])
                                            for a, b in zip(valid, valid[1:]))
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('input', type=Path)
    p.add_argument('--actor', required=True, type=lambda s: int(s, 0))
    p.add_argument('--target', required=True, type=lambda s: int(s, 0))
    p.add_argument('--out', type=Path)
    args = p.parse_args()
    text = args.input.read_text()
    try:
        data = json.loads(text)
        snapshots = data if isinstance(data, list) else [data]
    except json.JSONDecodeError:
        snapshots = [json.loads(line) for line in text.splitlines() if line.strip()]
    report = summarize(snapshots, args.actor, args.target)
    encoded = json.dumps(report, indent=2, allow_nan=False)+'\n'
    if args.out:
        args.out.write_text(encoded)
    else:
        print(encoded, end='')


if __name__ == '__main__':
    main()
