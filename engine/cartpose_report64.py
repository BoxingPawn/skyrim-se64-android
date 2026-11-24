"""Summarize private cartpose64 observations; sampling/dispatch is not coverage.

Usage: python3 cartpose_report64.py PRIVATE_DRIVER_LOG > PRIVATE_REPORT.json
This only reads retained text. It never opens a process, PE, save or device.
"""
import argparse
from collections import Counter
import json
import math
from pathlib import Path
import struct
import sys

BOOL_ROLES = {'papyrus_PlayIdle', 'papyrus_Is3DLoaded', 'PlayIdle_actor_check',
              'PlayIdle_process_check', 'BShkb_graph_has_data'}


def number(row, key):
    value = row.get(key)
    try:
        return int(value, 16 if value.startswith('0x') else 10)
    except (AttributeError, TypeError, ValueError):
        return None


def completed(row):
    """Independently check the recorded RET state before accepting a result."""
    rsp, entry, pc, ret = (number(row, k) for k in ('rsp', 'entry_rsp', 'pc', 'return_pc'))
    return (row.get('phase') == 'exit' and row.get('returned') == '1'
            and number(row, 'status') == 0 and number(row, 'error') == 0
            and row.get('return_valid') == '1' and None not in (rsp, entry, pc, ret)
            and 0 <= entry <= (1 << 64)-9 and rsp == entry+8 and pc == ret)


def summarize(lines, limit=16):
    phases, booleans, actors, errors, formats, vehicles = (Counter() for _ in range(6))
    examples, quest = [], []
    observations = malformed = rejected_returns = timestep_nonfinite = 0
    timestep_min = timestep_max = None
    for line in lines:
        if not line.startswith('cartpose64 '):
            continue
        observations += 1
        row = dict(part.split('=', 1) for part in line.split()[1:] if '=' in part)
        role, phase = row.get('role'), row.get('phase')
        if not role or phase not in ('enter', 'exit'):
            malformed += 1
            continue
        phases[(role, phase)] += 1
        if role == 'hkbBehaviorGraph_update' and phase == 'enter':
            bits = number(row, 'xmm2_lo')
            if bits is not None:
                dt = struct.unpack('<f', struct.pack('<I', bits & 0xffffffff))[0]
                if math.isfinite(dt):
                    timestep_min = dt if timestep_min is None else min(timestep_min, dt)
                    timestep_max = dt if timestep_max is None else max(timestep_max, dt)
                else:
                    timestep_nonfinite += 1
        if row.get('mq101_max_stage_228') is not None and len(quest) < limit:
            quest.append({k: row[k] for k in ('phase', 'role', 'sample', 'teb_tid',
                         'mq101_max_stage_228') if k in row})
        if not completed(row):
            rejected_returns += int(row.get('returned') == '1')
            continue
        if role in BOOL_ROLES:
            al = number(row, 'al')
            if al is not None:
                booleans[(role, al)] += 1
                actor = row.get('actor_form', 'unreadable')
                actors[(role, actor, al)] += 1
                if not al and len(examples) < limit:
                    examples.append({k: row[k] for k in ('role', 'sample', 'teb_tid',
                       'actor_form', 'actor_process_f8', 'actor_vehicle_1f0',
                       'mq101_max_stage_228', 'graph_handle_f0', 'handle_payload_88') if k in row})
        if role == 'hkserialize_load_resource':
            errors[(row.get('load_error_code', 'unreadable'), number(row, 'rax') == 0)] += 1
        if role == 'hkserialize_detect_format':
            formats[row.get('format_code', 'unreadable')] += 1
        if role == 'papyrus_SetVehicle':
            vehicles[(row.get('actor_form', 'unreadable'), row.get('actor_vehicle_1f0', 'unreadable'))] += 1
    def rows(counts, names):
        return [dict(zip(names, key if isinstance(key, tuple) else (key,)), observations=n)
                for key, n in sorted(counts.items())]
    return dict(schema='se64-cartpose-observations-v1', coverage_proved=False,
        scope='bounded dispatcher observations; re-entry can duplicate calls; absent rows are inconclusive',
        observations=observations, malformed=malformed, rejected_return_claims=rejected_returns,
        phases=rows(phases, ('role', 'phase')), boolean_returns=rows(booleans, ('role', 'al')),
        actor_returns=rows(actors, ('role', 'actor_form', 'al')),
        serializer_results=rows(errors, ('error_code', 'null_resource')),
        detected_formats=rows(formats, ('format_code',)),
        vehicle_fields=rows(vehicles, ('actor_form', 'vehicle_handle')),
        false_examples=examples, quest_examples=quest,
        timestep_observations=dict(min=timestep_min, max=timestep_max, nonfinite=timestep_nonfinite),
        maximum_stage_is_fragment_completion=False)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('log', type=Path)
    p.add_argument('--examples', type=int, default=16, choices=range(0, 257), metavar='0..256')
    args = p.parse_args()
    with args.log.open(errors='replace') as stream:
        result = summarize(stream, args.examples)
    print(json.dumps(result, indent=2, allow_nan=False))

if __name__ == '__main__':
    main()
