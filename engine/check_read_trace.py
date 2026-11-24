#!/usr/bin/env python3
"""Compare every captured synchronous original ReadFile with readonly source bytes.

This validates observed I/O only, never a complete archive parser or game boot.
The native diagnostic logs successful opens, opaque handles and full read blocks.
"""
import argparse
import hashlib
import json
from pathlib import Path, PureWindowsPath
import re


def check(run, game_root):
    opened, reads, sources, seeks = {}, [], {}, []
    per_run_handles, per_run_seeks = set(), []
    call = None
    guest_root = PureWindowsPath('Z:/SE64/Game')
    for line in (run / 'driver.log').read_text().splitlines():
        if (line.startswith('original_file_write_open ') and 'writer_profile=LocalAppData_Documents' in line
                or line.startswith('original_file_wide_open ') and 'save_profile_scoped=1' in line):
            fields = dict(re.findall(r'(result|status)=([^ ]+)', line))
            token = int(fields['result'], 0)
            if not int(fields['status']) and token != 0xffffffffffffffff:
                if not 0x7940000000 < token < 0x7a00000000 or token in opened or token in per_run_handles:
                    raise ValueError('invalid/colliding per-run file handle')
                per_run_handles.add(token)
        elif line.startswith('original_file_write_close '):
            fields = dict(re.findall(r'(handle|result|status)=([^ ]+)', line))
            if not int(fields['status']) and int(fields['result'], 0):
                token = int(fields['handle'], 0)
                if token not in per_run_handles:
                    raise ValueError('per-run close without a recorded open')
                per_run_handles.remove(token)
        elif line.startswith('original_file_seek '):
            if call is not None:
                raise ValueError('seek inside unfinished file call')
            fields = dict(re.findall(r'(handle|distance|method|result|status|position|returned)=([^ ]+)', line))
            if int(fields['status']):
                raise ValueError('unsupported native seek')
            if int(fields['result']):
                token = int(fields['handle'], 0)
                if token in per_run_handles:
                    # These mutable Documents/LocalAppData handles never had a
                    # readonly Game source capture. Account for them explicitly;
                    # do not silently attribute their seeks/bytes to the GOG
                    # oracle, or claim save serialization/load was verified.
                    actual = int(fields['position'], 0)
                    if not 0 <= int(fields['method']) <= 2 or ('returned' in fields and int(fields['returned'], 0) != actual):
                        raise ValueError('inconsistent per-run seek diagnostic')
                    per_run_seeks.append({**fields, 'source_bytes_verified': False})
                    continue
                if token not in opened:
                    raise ValueError('seek without a recorded Game/per-run open')
                source, old_position = opened[token]
                distance, method = int(fields['distance'], 0), int(fields['method'])
                if method and distance >= 1 << 63:
                    distance -= 1 << 64
                base = (0, old_position, source.stat().st_size)[method]
                expected, actual = base + distance, int(fields['position'], 0)
                if expected < 0 or expected != actual or ('returned' in fields and int(fields['returned'], 0) != actual):
                    raise ValueError('original seek offset mismatch')
                opened[token][1] = actual
                seeks.append({'source': str(source.relative_to(game_root.resolve())),
                              'previous_position': old_position, 'distance': distance,
                              'method': method, 'position': actual})
        elif line.startswith('original_file_call '):
            if call is not None:
                raise ValueError('unpaired native file call')
            call = dict(re.findall(r'(operation|arg[0-9]+)=([^ ]+)', line))
            call['operation'] = int(call['operation'])
        elif line.startswith('original_file_path path='):
            if call is None or call['operation'] != 0:
                raise ValueError('path without CreateFileA')
            call['path'] = line.split('path=', 1)[1]
        elif line.startswith('original_file_result '):
            if call is None:
                raise ValueError('result without native call')
            fields = dict(re.findall(r'(operation|result|status|bytes|capture)=([^ ]+)', line))
            operation = int(fields['operation'])
            if operation != call['operation'] or int(fields['status']):
                raise ValueError('failed/mismatched native import')
            result = int(fields['result'], 0)
            if operation == 0 and result != 0xffffffffffffffff:
                guest_path = PureWindowsPath(call['path'])
                if not guest_path.drive:  # relative to the declared guest cwd Z:\\SE64\\Game
                    guest_path = PureWindowsPath(guest_root) / guest_path
                relative = guest_path.relative_to(guest_root)
                if any(part in ('.', '..') for part in relative.parts):
                    raise ValueError('unexpected source path')
                source = game_root.resolve()
                for part in relative.parts:
                    matches = [p for p in source.iterdir() if p.name.casefold() == part.casefold()]
                    if len(matches) != 1:
                        raise ValueError(f'missing/ambiguous source component: {part}')
                    source = matches[0].resolve(strict=True)
                source.relative_to(game_root.resolve())
                if result in per_run_handles:
                    raise ValueError('Game handle collides with per-run registry')
                opened[result] = [source, 0]
                sources[str(relative)] = {'size': source.stat().st_size}
            elif operation == 2 and result:
                source, offset = opened[int(call['arg0'], 0)]
                capture = fields['capture']
                if not re.fullmatch(r'native-read-[0-9]+\.bin', capture):
                    raise ValueError('invalid capture name')
                actual = (run / capture).read_bytes()
                if len(actual) != int(fields['bytes']) or len(actual) > (int(call['arg2'], 0) & 0xffffffff):
                    raise ValueError('read size mismatch')
                with source.open('rb') as original:
                    original.seek(offset)
                    expected = original.read(len(actual))
                if actual != expected:
                    raise ValueError(f'original source mismatch: {source.name}@{offset}')
                opened[int(call['arg0'], 0)][1] += len(actual)
                reads.append({'source': str(source.relative_to(game_root.resolve())),
                              'offset': offset, 'bytes': len(actual), 'capture': capture,
                              'sha256': hashlib.sha256(actual).hexdigest()})
            elif operation == 3 and result:
                del opened[int(call['arg0'], 0)]
            call = None
    # An explicit unsupported frontier may leave a logged call without result.
    if not reads:
        raise ValueError('no captured successful native reads')
    return {'scope': 'all observed captured synchronous reads; no full archive/boot claim',
            'passed': True, 'sources': sources, 'read_count': len(reads),
            'total_bytes_equal': sum(r['bytes'] for r in reads), 'reads': reads, 'seeks': seeks,
            'per_run_seeks_not_source_verified': per_run_seeks,
            'per_run_save_load_verified': False,
            'incomplete_final_call': call, 'private_run': str(run)}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    parser.add_argument('--game-root', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = check(args.run, args.game_root)
    args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k not in ('reads', 'sources')}))
