#!/usr/bin/env python3
"""Summarize racy read-only VM observations without inventing execution counts.

Input JSONL stays private. Output contains counts/clock policy/positive quest
flags only. An unchanged IP or queue identity is never classified as a stall.
"""
import argparse
import json
from pathlib import Path


def summarize(snapshots, queues=()):
    count = 0
    first = last = None
    first_done = {}
    prior = {}
    changes = comparable = bracket_changes = interval_frames = 0
    prior_frame = None
    prior_focus = None
    frame_first = frame_last = None
    frame_ordered = True
    state_first = state_last = None
    for sample in snapshots:
        count += 1
        first = first or sample.get('utc')
        last = sample.get('utc')
        states = sample.get('vm_states_candidate')
        if state_first is None:
            state_first = states
        state_last = states
        frame = (sample.get('frame_context') or {}).get('frame')
        if isinstance(frame, int) and frame >= 0:
            if frame_last is not None and frame < frame_last:
                frame_ordered = False
            if frame_first is None:
                frame_first = frame
            frame_last = frame
        for stage, done in sample.get('quest', {}).get('stage_flags', {}).items():
            # Original byte flags use mask01; unknown strings/objects are not proof.
            if type(done) is bool and done or type(done) is int and 0 <= done <= 255 and done & 1:
                first_done.setdefault(str(stage), sample.get('utc'))
        current = {}
        focus = sample.get('vm_state_stack_subset', [])
        pair_bracketed = (isinstance(frame, int) and isinstance(prior_frame, int)
                          and frame >= prior_frame and focus == prior_focus)
        if pair_bracketed:
            interval_frames += frame - prior_frame
        for stack in sample.get('stacks', []):
            chain = stack.get('chain') or []
            if not chain:
                continue
            top = chain[0]
            ip = top.get('ip_candidate')
            if not isinstance(ip, int):
                continue
            key = (stack.get('id'), stack.get('address'), top.get('address'),
                   top.get('function'))
            current[key] = ip
            if key in prior and focus == prior_focus:
                comparable += 1
                changes += ip != prior[key]
                if pair_bracketed:
                    bracket_changes += ip != prior[key]
        prior = current
        prior_frame = frame
        prior_focus = focus
    qfirst = qlast = None
    common = None
    qcount = 0
    qstart = qend = None
    for queue in queues:
        qcount += 1
        qstart = qstart or queue.get('utc')
        qend = queue.get('utc')
        census = {k: queue.get(k) for k in
                  ('linked_count', 'overflow_count', 'overstressed827c')}
        if qfirst is None:
            qfirst = census
        qlast = census
        identities = {(r['type'], r['stack_pointer'], r['query_pointer'])
                      for r in queue.get('rows_private', [])}
        common = identities if common is None else common & identities
    frame_delta = (frame_last - frame_first if frame_ordered and
                   frame_first is not None and frame_last is not None else None)
    return {
        'snapshots': count, 'first_utc': first, 'last_utc': last,
        'first_observed_done_stage_flags': first_done,
        'vm_states_candidate_first': state_first,
        'vm_states_candidate_last': state_last,
        'sampled_top_ip_changes': changes,
        'comparable_top_frame_pairs': comparable,
        'bracketed_present_delta': frame_delta,
        'ip_changes_with_present_brackets': bracket_changes,
        'sum_same_scope_present_intervals': interval_frames,
        'sampled_ip_changes_per_bracketed_present':
            bracket_changes / interval_frames if interval_frames > 0 else None,
        'executed_papyrus_ops': None,
        'executed_papyrus_ops_per_frame': None,
        'queue_samples': qcount, 'queue_first_utc': qstart,
        'queue_last_utc': qend, 'queue_first': qfirst, 'queue_last': qlast,
        'queue_identities_in_every_sample': len(common) if common is not None else None,
        'first_last_frames_ordered': frame_ordered,
        'scope': 'racy sampled identities/IPs and positive flags; IP changes are not '
                 'executed ops, frames are independently sampled, persistent queue '
                 'identities do not prove continuous nonservice or starvation; '
                 'no completed setter/fragment or later quest milestone inferred',
    }


def rows(path):
    if path is None:
        return
    with path.open() as stream:
        for line in stream:
            if line.strip():
                yield json.loads(line)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--snapshots', type=Path, required=True)
    parser.add_argument('--queues', type=Path)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    result = summarize(rows(args.snapshots), rows(args.queues))
    args.out.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result))


if __name__ == '__main__':
    main()
