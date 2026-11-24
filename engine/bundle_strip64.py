#!/usr/bin/env python3
"""Strip an owned ELF copy only after proving its loaded bytes are unchanged.

Keep the unstripped input for symbol-based ABI/frontier/layout audits. Removing
nonloaded symbols reduces file/APK size; this is not a resident-memory saving.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess


def elf_loads(path):
    with Path(path).open('rb') as f:
        h = f.read(64)
        if h[:6] != b'\x7fELF\x02\x01' or len(h) != 64:
            raise ValueError('expected little-endian ELF64')
        offset = struct.unpack_from('<Q', h, 32)[0]
        size, count = struct.unpack_from('<HH', h, 54)
        if size != 56 or not count:
            raise ValueError('invalid program headers')
        f.seek(offset)
        raw = f.read(size * count)
        if len(raw) != size * count:
            raise ValueError('truncated program headers')
        loads = [p for i in range(count)
                 if (p := struct.unpack_from('<IIQQQQQQ', raw, i * size))[0] == 1]
        if not loads:
            raise ValueError('missing load segments')
        # Only the ELF section-directory location and dimensions may change.
        masked = h[:40] + bytes(8) + h[48:58] + bytes(6)
        return masked, raw, loads


def range_sha(path, offset, count):
    digest = hashlib.sha256()
    with Path(path).open('rb') as f:
        f.seek(offset)
        while count:
            data = f.read(min(count, 1024 * 1024))
            if not data:
                raise ValueError('truncated load segment')
            digest.update(data)
            count -= len(data)
    return digest.hexdigest()


def verify_loaded_equal(original, stripped):
    before, after = elf_loads(original), elf_loads(stripped)
    if before != after:
        raise ValueError('ELF identity/program headers/load ranges changed')
    rows = []
    for p in before[2]:
        offset, count = p[2], p[5]
        # Header differences have already been constrained byte-for-byte above.
        skip = min(count, max(0, 64 - offset))
        offset, count = offset + skip, count - skip
        a, b = range_sha(original, offset, count), range_sha(stripped, offset, count)
        if a != b:
            raise ValueError('loaded bytes changed at offset ' + hex(offset))
        rows.append(dict(offset=offset, bytes=count, sha256=a))
    return dict(passed=True, unchanged_program_headers=True,
                loaded_ranges=rows, original_bytes=Path(original).stat().st_size,
                stripped_bytes=Path(stripped).stat().st_size,
                scope='all PT_LOAD bytes equal except constrained section-directory header fields; no execution')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--input', required=True)
    p.add_argument('--output', required=True)
    p.add_argument('--strip', required=True)
    p.add_argument('--report', required=True)
    args = p.parse_args()
    source, out = Path(args.input), Path(args.output)
    if source.resolve() == out.resolve() or out.exists():
        p.error('output must be a new, separate owned file')
    subprocess.run([args.strip, '--strip-unneeded', '-o', str(out), str(source)], check=True)
    report = verify_loaded_equal(source, out)
    for name, file in [('original', source), ('stripped', out)]:
        with file.open('rb') as f:
            report[name + '_sha256'] = hashlib.file_digest(f, 'sha256').hexdigest()
    Path(args.report).write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report))


if __name__ == '__main__':
    main()
