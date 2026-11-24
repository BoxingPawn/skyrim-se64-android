#!/usr/bin/env python3
"""Read-only scene phase/action metadata; no guest execution or quest writes.

Use the project's skyrim_data records/subrecords reader via --tools-dir.
Raw game records and bytecode are never emitted. A selected package is not proof
of travel, and action status bits require a separately validated runtime layout.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys


def integer(data, size=4):
    if len(data) != size:
        raise ValueError('unexpected integer width')
    return int.from_bytes(data, 'little')


def string(data):
    return data.rstrip(b'\0').decode('utf-8', 'replace')


def scene_metadata(subs):
    phases, actions = [], []
    phase = action = None
    section = 0
    quest = None
    edid = None
    for tag, data in subs:
        if action is not None:
            if tag == b'ANAM':
                if data:
                    raise ValueError('nested or unterminated scene action')
                for name in ['id', 'start', 'end', 'actor_alias']:
                    if name not in action:
                        raise ValueError('missing scene action '+name)
                if action['start'] > action['end']:
                    raise ValueError('reversed scene action phase range')
                actions.append(action)
                action = None
                continue
            if tag in (b'ALID', b'INAM', b'ENAM', b'FNAM'):
                action[{b'ALID': 'actor_alias', b'INAM': 'id',
                        b'ENAM': 'end', b'FNAM': 'flags'}[tag]] = integer(data)
            elif tag == b'SNAM':
                if 'start' not in action:
                    action['start'] = integer(data)
                elif action['type'] == 'timer' and len(data) == 4:
                    action['duration_seconds'] = struct.unpack('<f', data)[0]
                else:
                    raise ValueError('unexpected duplicate action SNAM')
            elif tag == b'PNAM':
                action.setdefault('packages', []).append(integer(data))
            elif tag == b'DATA' and action['type'] == 'dialogue':
                action['topic'] = integer(data)
            continue
        if tag == b'HNAM':
            if data:
                raise ValueError('nonempty phase marker')
            if phase is None:
                phase = {'index': len(phases), 'label': '',
                         'start_conditions': 0, 'completion_conditions': 0}
                section = 0
            else:
                phases.append(phase)
                phase = None
            continue
        if phase is not None:
            if tag == b'NAM0':
                phase['label'] = string(data)
            elif tag == b'NEXT':
                section += 1
            elif tag == b'CTDA':
                if len(data) != 32 or section > 1:
                    raise ValueError('condition outside declared phase profile')
                phase['start_conditions' if section == 0 else 'completion_conditions'] += 1
            continue
        if tag == b'ANAM' and data:
            kind = integer(data, 2)
            if kind > 2:
                raise ValueError('unknown scene action type')
            action = {'type': ['dialogue', 'package', 'timer'][kind], 'flags': 0}
        elif tag == b'PNAM':
            quest = integer(data)
        elif tag == b'EDID':
            edid = string(data)
    if action is not None or phase is not None:
        raise ValueError('unterminated scene structure')
    if any(a['end'] >= len(phases) for a in actions):
        raise ValueError('action phase exceeds scene phase table')
    return {'edid': edid, 'quest': quest, 'phases': phases, 'actions': actions}


def phase_report(scene, index, runtime=None):
    if not 0 <= index < len(scene['phases']):
        raise ValueError('phase index out of range')
    result = {**scene['phases'][index], 'actions': []}
    observed = {}
    if runtime is not None:
        if runtime.get('phase') != index:
            raise ValueError('runtime observation is for another phase')
        observed = {a['action_id18_candidate'] & 0x7fffffff: a
                    for a in runtime['actions']}
    for action in scene['actions']:
        if action['start'] <= index <= action['end']:
            row = dict(action)
            if action['id'] in observed:
                state = observed[action['id']]['flags14_candidate']
                row['observed_started_bit0'] = bool(state & 1)
                row['observed_complete_bit1'] = bool(state & 2)
            result['actions'].append(row)
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--tools-dir', type=Path, required=True)
    p.add_argument('--esm', type=Path, required=True)
    p.add_argument('--scene', type=lambda s: int(s, 0), required=True)
    p.add_argument('--phase', type=int, required=True)
    p.add_argument('--runtime', type=Path)
    a = p.parse_args()
    sys.path.insert(0, str(a.tools_dir.resolve()))
    from skyrim_data import records, subrecords
    for kind, form, flags, cell, data in records(a.esm):
        if form == a.scene:
            if kind != b'SCEN':
                raise ValueError('requested form is not a scene')
            scene = scene_metadata(subrecords(data))
            result = {'scene': hex(form), 'edid': scene['edid'],
                      'quest': hex(scene['quest']) if scene['quest'] else None,
                      'source_record_sha256': hashlib.sha256(data).hexdigest(),
                      'phase_count': len(scene['phases']),
                      'action_count': len(scene['actions']),
                      'phase': phase_report(scene, a.phase,
                          json.loads(a.runtime.read_text()) if a.runtime else None),
                      'scope': 'static original ESM metadata; optional racy runtime bits '
                               'do not establish package execution, input requirements, '
                               'or a coherent concurrent CPU oracle'}
            print(json.dumps(result, indent=2))
            return
    raise ValueError('scene form not found')


if __name__ == '__main__':
    main()
