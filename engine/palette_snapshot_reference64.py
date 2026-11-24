"""Independent float32 skin-palette audit for private read-only snapshots.

Input is the helgen28 snapshot/contained-oracle fixture schema, not a general
NiSkin loader. No guest execution or writes. Original bytes remain private.
"""
import argparse
import gzip
import json
import math
from pathlib import Path
import struct


def f32(value):
    result = struct.unpack('<f', struct.pack('<f', value))[0]
    if not math.isfinite(result):
        raise ValueError('non-finite result outside this reference profile')
    return result


def dot3(a, b):
    return f32(f32(f32(a[0] * b[0]) + f32(a[1] * b[1])) + f32(a[2] * b[2]))


def transform_values(raw):
    if len(raw) != 52:
        raise ValueError('expected 52-byte transform')
    values = struct.unpack('<13f', raw)
    if not all(math.isfinite(x) for x in values):
        raise ValueError('non-finite transform outside reference profile')
    return values


def compose(a, b):
    rotation = [dot3(a[3*i:3*i+3], [b[j], b[3+j], b[6+j]])
                for i in range(3) for j in range(3)]
    translation = [f32(f32(dot3(a[3*i:3*i+3], b[9:12]) * a[12]) + a[9+i])
                   for i in range(3)]
    return rotation + translation + [f32(a[12] * b[12])]


def expected_palette(worlds, bind, initial):
    count = len(worlds)
    if not 0 < count <= 100 or len(bind) != 88 * count or len(initial) != 48 * count:
        raise ValueError('invalid bounded bone/bind/output lengths')
    result = bytearray(initial)
    for i, world in enumerate(worlds):
        if world is None:
            continue
        a = transform_values(world)
        b = transform_values(bind[88*i:88*i+52])
        c = compose(a, b)
        packed = []
        for row in range(3):
            packed.extend([f32(c[3*row+j] * c[12]) for j in range(3)] + [c[9+row]])
        result[48*i:48*i+48] = struct.pack('<12f', *packed)
    return bytes(result)


def audit(snapshot, poses):
    selected = [r for r in snapshot['skins'] if r['reread_equal']]
    stride = 4 + 2 * 100 * 48
    if len(poses) != stride * len(selected):
        raise ValueError('fixed100 native/lift pose row count/length mismatch')
    rows = []
    for i, row in enumerate(selected):
        count = row['bone_count']
        if not 0 < count <= 100 or len(row['worlds_private']) != count:
            raise ValueError('invalid bounded bone count')
        if struct.unpack_from('<I', poses, i * stride)[0] != i:
            raise ValueError('unexpected oracle trial index')
        captured = bytes.fromhex(row['current_private'])
        initial = captured or bytes(48 * count)
        expected = expected_palette(
            [bytes.fromhex(x) if x is not None else None for x in row['worlds_private']],
            bytes.fromhex(row['bind_private']), initial)
        at = i * stride + 4
        native = poses[at:at+48*count]
        lifted = poses[at+4800:at+4800+48*count]
        rows.append({'source': row.get('source'), 'bones': count,
                     'reference_native_equal': expected == native,
                     'native_lift_equal': native == lifted,
                     'captured_current_equal': native == captured if captured else None,
                     'different_reference_bytes': sum(x != y for x, y in zip(expected, native))})
    return {'schema': 'se64-palette-numerical-reference-v1', 'cases': len(rows),
            'reference_native_equal': sum(r['reference_native_equal'] for r in rows),
            'native_lift_equal': sum(r['native_lift_equal'] for r in rows),
            'captured_current_equal': sum(r['captured_current_equal'] is True for r in rows),
            'captured_current_mismatch': sum(r['captured_current_equal'] is False for r in rows),
            'scope': 'RN finite float32 numerical fixtures. Snapshot rereads are not atomic '
                     'guest-call or Draw captures. Missing current arrays are not passes.',
            'rows': rows}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--snapshot', type=Path, required=True)
    parser.add_argument('--poses', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    data = args.poses.read_bytes()
    if args.poses.suffix == '.gz':
        data = gzip.decompress(data)
    result = audit(json.loads(args.snapshot.read_text()), data)
    args.out.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k != 'rows'}))
    return 0 if result['reference_native_equal'] == result['native_lift_equal'] == result['cases'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
