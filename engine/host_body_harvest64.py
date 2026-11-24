#!/usr/bin/env python3
"""Read-only extraction of pinned HOST body metadata, never execution coverage.

Pass explicit metadata files, not a live run directory. Request manifests prove
compilation requests; ready records prove publication; bundle manifests prove
availability. None alone proves that original instructions executed. Output
contains private addresses and must stay outside the source repository.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct

MAIN_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
HEX_SHA = re.compile(r'[0-9a-f]{64}')
REQUEST = re.compile(r'[0-9a-f]{16}-([0-9a-f]{16})')


def digest(value):
    if not isinstance(value, str) or not HEX_SHA.fullmatch(value):
        raise ValueError('invalid SHA256 metadata')
    return value


def address(value):
    if isinstance(value, bool) or not isinstance(value, (str, int)):
        raise ValueError('address must be an integer or integer string')
    result = int(value, 0) if isinstance(value, str) else int(value)
    if not 0 < result < 1 << 64:
        raise ValueError('address outside full64 range')
    return result


def request_targets(events):
    if not isinstance(events, list):
        raise ValueError('request events must be a list')
    setups = [row for row in events if row.get('phase') == 'setup']
    if len(setups) != 1 or setups[0].get('image_sha256') != MAIN_SHA:
        raise ValueError('missing, multiple or foreign setup image')
    runtime = digest(setups[0].get('runtime_sha256'))
    rows = {}
    for row in events:
        if row.get('phase') != 'compiled_NOT_execution':
            continue
        match = REQUEST.fullmatch(row.get('request', ''))
        if match is None:
            raise ValueError('invalid request identity')
        target = address(int(match[1], 16))
        if 'target' in row and address(row['target']) != target:
            raise ValueError('request and target disagree')
        source = digest(row.get('body_source_sha256'))
        # Preserve incompatibilities as distinct records; this is an inventory,
        # not permission to reuse old machine code in a new bundle.
        rows.setdefault(target, set()).add((runtime, source))
    return rows


def ready_target(text):
    fields = text.split()
    if len(fields) != 4 or not re.fullmatch('[0-9a-f]{16}', fields[0]):
        raise ValueError('invalid ready record')
    return address(int(fields[0], 16)), tuple(digest(x) for x in fields[1:])


def bundle_targets(manifest):
    if manifest.get('main_image_sha256') != MAIN_SHA:
        raise ValueError('bundle main image pin mismatch')
    digest(manifest.get('runtime_sha256'))
    rows = manifest.get('entries')
    if not isinstance(rows, list) or manifest.get('count') != len(rows):
        raise ValueError('bundle count mismatch')
    result = set()
    for row in rows:
        target = address(row['target'])
        digest(row['image_sha256']); digest(row['source_sha256'])
        if target in result:
            raise ValueError('duplicate bundle root')
        result.add(target)
    return result


def decode_cached_abi(data):
    """Decode the literal published SeBodyAbi64, without loading native code."""
    if len(data) < 16:
        raise ValueError('truncated ABI')
    version, cpu_size, pointer_size, fields = struct.unpack_from('<4I', data)
    target_offset = 16 + fields * 8
    minimum = target_offset + 8 + 3 * 65
    if version != 1 or pointer_size != 8 or not 1 <= fields <= 64:
        raise ValueError('unsupported ABI header')
    if len(data) != (minimum+7)//8*8 or not 128 <= cpu_size <= 1048576:
        raise ValueError('ABI size mismatch')
    offsets = struct.unpack_from('<'+'Q'*fields, data, 16)
    if offsets[0] != 0 or any(offset >= cpu_size for offset in offsets):
        raise ValueError('invalid CPU offsets')
    target = address(struct.unpack_from('<Q', data, target_offset)[0])
    hashes = []
    for i in range(3):
        raw = data[target_offset+8+65*i:target_offset+8+65*(i+1)]
        if len(raw) != 65 or raw[-1] != 0:
            raise ValueError('invalid inline ABI digest')
        hashes.append(digest(raw[:-1].decode('ascii')))
    return target, tuple(hashes)


def cache_target(path):
    """Read an exact static ABI object from a cached AMD64 ELF .symtab."""
    with Path(path).open('rb') as f:
        header = f.read(64)
        if (len(header) != 64 or header[:6] != b'\x7fELF\x02\x01'
                or struct.unpack_from('<HH', header, 16) != (3, 62)):
            raise ValueError('expected AMD64 shared ELF')
        shoff = struct.unpack_from('<Q', header, 40)[0]
        stride, count = struct.unpack_from('<HH', header, 58)
        if stride != 64 or not 0 < count < 4096:
            raise ValueError('invalid ELF section table')
        f.seek(shoff); data = f.read(count*stride)
        if len(data) != count*stride:
            raise ValueError('truncated ELF section table')
        sections = [struct.unpack_from('<IIQQQQIIQQ', data, i*stride) for i in range(count)]
        matches = []
        for section in sections:
            if section[1] != 2:
                continue
            if section[9] != 24 or section[5] % 24 or section[6] >= count:
                raise ValueError('invalid symbol table')
            strings = sections[section[6]]
            f.seek(strings[4]); names = f.read(strings[5])
            f.seek(section[4]); symbols = f.read(section[5])
            for pos in range(0, len(symbols), 24):
                name, info, other, index, value, size = struct.unpack_from('<IBBHQQ', symbols, pos)
                if name >= len(names) or names[name:names.find(b'\0', name)] != b'abi':
                    continue
                if info & 15 != 1 or not 0 < index < count:
                    raise ValueError('ABI symbol is not a defined object')
                owner = sections[index]
                if owner[1] == 8 or not owner[2] & 2 or not owner[3] <= value <= value+size <= owner[3]+owner[5]:
                    raise ValueError('ABI is not backed by allocated section data')
                f.seek(owner[4]+value-owner[3]); matches.append(decode_cached_abi(f.read(size)))
        if len(matches) != 1:
            raise ValueError('missing or duplicate literal ABI object')
        return matches[0]


def classify(targets, roots, labels):
    """Both lookup sets must come from a paired, independently checked ELF."""
    return {hex(t): ('root' if t in roots else 'label' if t in labels else 'missing')
            for t in sorted(set(targets))}


def harvest(paths):
    result = {'scope': 'compile/publication/availability metadata; NOT execution coverage',
              'sources': [], 'targets': {}}
    for kind, path in paths:
        data = Path(path).read_bytes()
        if kind == 'request':
            targets = request_targets(json.loads(data))
        elif kind == 'ready':
            target, _ = ready_target(data.decode('ascii')); targets = [target]
        elif kind == 'bundle':
            targets = bundle_targets(json.loads(data))
        elif kind == 'cache':
            target, _ = cache_target(path); targets = [target]
        else:
            raise ValueError('unknown metadata kind')
        source = len(result['sources'])
        result['sources'].append({'kind': kind, 'path': str(path),
                                  'sha256': hashlib.sha256(data).hexdigest(),
                                  'targets': len(targets)})
        for target in targets:
            result['targets'].setdefault(hex(target), {}).setdefault(kind, []).append(source)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for kind in ('request', 'ready', 'bundle', 'cache'):
        parser.add_argument('--'+kind, type=Path, action='append', default=[])
    parser.add_argument('--elf', type=Path)
    parser.add_argument('--elf-manifest', type=Path)
    parser.add_argument('--out', required=True, type=Path)
    args = parser.parse_args()
    paths = [(k, p) for k in ('request', 'ready', 'bundle', 'cache') for p in getattr(args, k)]
    if not paths:
        parser.error('at least one explicit metadata file is required')
    result = harvest(paths)
    if bool(args.elf) != bool(args.elf_manifest):
        parser.error('ELF and its exact manifest must be supplied together')
    if args.elf:
        from bundle_frontier_elf64 import load_bundle
        index = load_bundle(args.elf, args.elf_manifest)
        result['availability'] = classify(map(lambda x: int(x, 0), result['targets']),
                                          index['roots'], set(index['labels']))
    args.out.write_text(json.dumps(result, separators=(',', ':'))+'\n')
    print(json.dumps({'sources': len(result['sources']), 'targets': len(result['targets']),
                      'execution_coverage': False}))


if __name__ == '__main__':
    main()
