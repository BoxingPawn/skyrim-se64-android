#!/usr/bin/env python3
"""Read archived SE64 counters; never launch, attach to, or modify a game.

Watchdog records lack timestamps. Adjacent D3D11 timings and XAudio monotonic
timestamps bound their time. Rates use the declared watchdog period, accompanied
by independently bracketed elapsed-time/rate ranges. These are observational
wall rates, not native retired-instruction measurements or isolated ISA costs.
"""
from __future__ import annotations

import bisect
import gzip
import hashlib
import json
import re
from dataclasses import dataclass, field
from pathlib import Path


WATCH = re.compile(rb'watch (main|child) idx=(\d+) id=(\d+) steps=(\d+) rip=(0x[0-9a-f]+)')
TIMING = re.compile(rb'd3d11_timing presents=(\d+) wall_ms=(\d+) d3d11_ms=(\d+) present_ms=(\d+)')
AUDIO = re.compile(rb'xaudio_mixer_pacing64 ([^\n]*)')
TURN = re.compile(rb'tid(\d+)=held(\d+)ms/wait(\d+)ms/n(\d+)')


@dataclass
class Trace:
    watches: list = field(default_factory=list)
    timings: list = field(default_factory=list)
    audio: list = field(default_factory=list)
    turns: list = field(default_factory=list)
    sha256: str = ''
    uncompressed_bytes: int = 0
    clock_shift: tuple | None = None


def load_trace(path: str | Path, publication_slack_s: float = 1.0) -> Trace:
    """Keep metadata only; the digest authenticates uncompressed original log bytes.

    Audio mono_ns and D3D wall_ms use the same native monotonic clock with
    different origins. Their constant shift is intersected across observations.
    Publication slack is explicit: these cross-thread lines are not atomic.
    An inconsistent clock model raises instead of manufacturing timestamps.
    """
    path = Path(path)
    result = Trace()
    digest = hashlib.sha256()
    current = None
    opener = gzip.open if path.suffix == '.gz' else open
    with opener(path, 'rb') as stream:
        for line in stream:
            offset = result.uncompressed_bytes
            result.uncompressed_bytes += len(line)
            digest.update(line)
            match = WATCH.search(line)
            if match:
                kind, index, guest_id, steps, rip = match.groups()
                if kind == b'main':
                    current = {'ordinal': len(result.watches), 'offset': offset,
                               'counters': {}, 'counter_offsets': {}, 'rip': {}, 'guest_ids': {}}
                    result.watches.append(current)
                if current is None:
                    raise ValueError('child watch before main marker')
                key = 'main' if kind == b'main' else str(int(index))
                if key in current['counters']:
                    raise ValueError('duplicate thread in watchdog block')
                current['counters'][key] = int(steps)
                current['guest_ids'][key] = int(guest_id)
                current['counter_offsets'][key] = offset
                current['rip'][key] = rip.decode()
            match = TIMING.search(line)
            if match:
                presents, wall, bridge, present = map(int, match.groups())
                result.timings.append({'offset': offset, 'presents': presents,
                                       'wall_s': wall / 1000,
                                       'd3d11_ms': bridge, 'present_ms': present})
            match = AUDIO.search(line)
            if match:
                values = {k.decode(): int(v) for k, v in
                          re.findall(rb'([a-z_]+)=(-?\d+)', match[1])}
                if 'mono_ns' in values:
                    result.audio.append({'offset': offset, **values})
            if b'turn_profile ' in line:
                values = {str(int(tid)): {'held_ms': int(held), 'wait_ms': int(wait),
                                         'entries': int(entries)}
                          for tid, held, wait, entries in TURN.findall(line)}
                if values:
                    result.turns.append({'offset': offset, 'threads': values})
    result.sha256 = digest.hexdigest()
    timing_offsets = [x['offset'] for x in result.timings]
    shift_lo, shift_hi = -float('inf'), float('inf')
    for record in result.audio:
        i = bisect.bisect_left(timing_offsets, record['offset'])
        if 0 < i < len(result.timings):
            before, after = result.timings[i-1:i+1]
            mono_s = record['mono_ns'] / 1e9
            shift_lo = max(shift_lo, mono_s - after['wall_s'] - publication_slack_s)
            shift_hi = min(shift_hi, mono_s - before['wall_s'] + publication_slack_s)
    if result.audio and shift_lo != -float('inf'):
        if shift_lo > shift_hi:
            raise ValueError('inconsistent native monotonic log clocks')
        result.clock_shift = (shift_lo, shift_hi)
    for record in result.watches + result.audio + result.turns:
        record['time_bounds_s'] = clock_bounds(result, record['offset'], publication_slack_s)
    return result


def clock_bounds(trace: Trace, offset: int, slack: float = 1.0) -> list | None:
    """Empirical timestamp bracket, assuming publication delay <= slack seconds."""
    lo, hi = -float('inf'), float('inf')
    i = bisect.bisect_left([x['offset'] for x in trace.timings], offset)
    if i:
        lo = trace.timings[i-1]['wall_s'] - slack
    if i < len(trace.timings):
        hi = trace.timings[i]['wall_s'] + slack
    if trace.clock_shift:
        shift_lo, shift_hi = trace.clock_shift
        j = bisect.bisect_left([x['offset'] for x in trace.audio], offset)
        if j:
            lo = max(lo, trace.audio[j-1]['mono_ns']/1e9 - shift_hi - slack)
        if j < len(trace.audio):
            hi = min(hi, trace.audio[j]['mono_ns']/1e9 - shift_lo + slack)
    if lo == -float('inf') or hi == float('inf'):
        return None
    if lo > hi:
        raise ValueError('record ordering exceeds declared publication tolerance')
    return [lo, hi]


def elapsed_bounds(first: list, last: list) -> list:
    lower, upper = last[0] - first[1], last[1] - first[0]
    if lower <= 0 or upper < lower:
        raise ValueError('overlapping or reversed endpoint time brackets')
    return [lower, upper]


def counter_rates(first: dict, last: dict, elapsed: float,
                  elapsed_range: list | None = None) -> dict:
    if elapsed <= 0:
        raise ValueError('non-positive interval')
    values = {}
    # An absent live-thread sample is NOT zero or a proved final counter.
    for key in sorted(first.keys() & last.keys(), key=lambda s: (-1 if s == 'main' else int(s))):
        delta = last[key] - first[key]
        if delta < 0:
            raise ValueError('counter reset / mixed processes / reused slot')
        row = {'delta_steps': delta, 'steps_per_wall_second': delta / elapsed}
        if elapsed_range:
            row['rate_bounds_per_second'] = [delta / elapsed_range[1], delta / elapsed_range[0]]
        values[key] = row
    return values


def watch_window(trace: Trace, begin_s: float, end_s: float, period_s: float = 15) -> dict:
    rows = [r for r in trace.watches if r['time_bounds_s'] and
            begin_s <= r['time_bounds_s'][0] and r['time_bounds_s'][1] <= end_s]
    if len(rows) < 2:
        raise ValueError('insufficient phase-contained watchdog samples')
    first, last = rows[0], rows[-1]
    seen_ids = {}
    for row in rows:
        for key, guest_id in row.get('guest_ids', {}).items():
            if key in seen_ids and seen_ids[key] != guest_id:
                raise ValueError('guest slot identity changed inside phase')
            seen_ids[key] = guest_id
    measured_range = elapsed_bounds(first['time_bounds_s'], last['time_bounds_s'])
    nominal = (last['ordinal'] - first['ordinal']) * period_s
    if not measured_range[0] <= nominal <= measured_range[1]:
        raise ValueError('watchdog cadence not validated by independent clocks')
    return {'requested_wall_window_s': [begin_s, end_s],
            'first': first, 'last': last, 'sample_count': len(rows),
            'elapsed_s': nominal, 'elapsed_bounds_s': measured_range,
            'time_method': 'nominal watchdog cadence; validated against adjacent D3D/audio clocks',
            'rates': counter_rates(first['counters'], last['counters'], nominal, measured_range)}


def host_window(rows: list, begin_utc: str, end_utc: str) -> dict:
    selected = [r for r in rows if begin_utc <= r['observed_utc'] <= end_utc]
    if len(selected) < 2:
        raise ValueError('insufficient timestamped HOST samples')
    first, last = selected[0], selected[-1]
    seen_ids = {}
    for row in selected:
        for thread in row['children']:
            key = thread['index']
            guest_id = thread.get('id')
            if key in seen_ids and seen_ids[key] != guest_id:
                raise ValueError('HOST guest slot identity changed inside phase')
            seen_ids[key] = guest_id
    def counters(row):
        return {'main': row['main']['steps'],
                **{str(t['index']): t['steps'] for t in row['children']}}
    if (first['native_pid'], first['main']['cpu_address']) != (last['native_pid'], last['main']['cpu_address']):
        raise ValueError('mixed HOST process identity')
    elapsed = (last['monotonic_ns']-first['monotonic_ns'])/1e9
    return {'requested_utc_window': [begin_utc, end_utc],
            'first_utc': first['observed_utc'], 'last_utc': last['observed_utc'],
            'first_monotonic_ns': first['monotonic_ns'], 'last_monotonic_ns': last['monotonic_ns'],
            'sample_count': len(selected), 'elapsed_s': elapsed,
            'rates': counter_rates(counters(first), counters(last), elapsed),
            'native_main_cpu_s': sum(last['native_cpu']['main'][k]-first['native_cpu']['main'][k]
                                     for k in ('utime_ticks', 'stime_ticks'))/first['native_cpu']['clk_tck']}


def row_delta(first: dict, last: dict, keys: list) -> dict:
    values = {}
    for key in keys:
        if key not in first or key not in last:
            continue
        delta = last[key]-first[key]
        if delta < 0:
            raise ValueError('cumulative metadata counter reset')
        values[key] = delta
    return values


def phase_diagnostics(trace: Trace, begin_s: float, end_s: float) -> dict:
    out = {}
    timings = [r for r in trace.timings if begin_s <= r['wall_s'] <= end_s]
    if len(timings) >= 2:
        first, last = timings[0], timings[-1]
        elapsed = last['wall_s']-first['wall_s']
        out['graphics'] = {'elapsed_s': elapsed, 'first_present': first['presents'],
                           'last_present': last['presents'],
                           'presents_per_second': (last['presents']-first['presents'])/elapsed,
                           **row_delta(first, last, ['d3d11_ms', 'present_ms']),
                           'scope': 'bridge wall durations overlap guest waits/turn reacquisition; Present is included in D3D11'}
    audio = [r for r in trace.audio if r['time_bounds_s'] and
             begin_s <= r['time_bounds_s'][0] and r['time_bounds_s'][1] <= end_s]
    if len(audio) >= 2:
        first, last = audio[0], audio[-1]
        elapsed = (last['mono_ns']-first['mono_ns'])/1e9
        out['audio'] = {'elapsed_s': elapsed,
                        **row_delta(first, last, ['guest_steps', 'thread_cpu_ns', 'mix_cpu_ns',
                                                 'original_reverb_cpu_ns', 'turn_wait_ns',
                                                 'graph_frames', 'sink_wall_ns']),
                        'native_tid': first.get('native_tid'),
                        'scope': 'native mixer thread; original isolated reverb CPU is included; guest_steps excludes isolated DSP CPU contexts'}
    turns = [r for r in trace.turns if r['time_bounds_s'] and
             begin_s <= r['time_bounds_s'][0] and r['time_bounds_s'][1] <= end_s]
    if len(turns) >= 2:
        first, last = turns[0], turns[-1]
        out['turn'] = {'first_time_bounds_s': first['time_bounds_s'],
                       'last_time_bounds_s': last['time_bounds_s'],
                       'elapsed_bounds_s': elapsed_bounds(first['time_bounds_s'], last['time_bounds_s']),
                       'threads': {tid: row_delta(first['threads'][tid], last['threads'][tid],
                                                  ['held_ms', 'wait_ms', 'entries'])
                                   for tid in first['threads'].keys() & last['threads'].keys()},
                       'scope': 'completed turn-held/wait wall intervals, overlapping across threads; not CPU time'}
    return out


def bundle_comparison(host_path: str | Path, arm_path: str | Path) -> dict:
    host, arm = (json.loads(Path(p).read_text()) for p in (host_path, arm_path))
    host_records = {r['target']: r for r in host['entries']}
    arm_records = {r['target']: r for r in arm['entries']}
    common = host_records.keys() & arm_records.keys()
    return {'common': len(common),
            'equal_canonical_records': sum(host_records[k] == arm_records[k] for k in common),
            'host_only': sorted(host_records.keys()-arm_records.keys()),
            'arm_only': sorted(arm_records.keys()-host_records.keys()),
            'runtime_equal': host['runtime_sha256'] == arm['runtime_sha256'],
            'scope': 'canonical source metadata equality; not execution coverage, native binary equality or equal compiler flags'}
