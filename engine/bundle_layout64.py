#!/usr/bin/env python3
"""Offline ELF/body layout measurements. Samples and compilation hints stay distinct.

Page counts cover complete native function extents; they are conservative layout
estimates, not a measurement of executed instructions or resident pages.
"""
import argparse
import bisect
import collections
import hashlib
import json
from pathlib import Path
import re
import struct

from bundle_frontier_elf64 import load_symtab, find_symbol, vaddr_to_offset


def read_profile(path, roots):
    value = json.loads(Path(path).read_text())
    if value.get('format') != 1 or not isinstance(value.get('targets'), list):
        raise ValueError('layout profile format/targets')
    ordered = []
    for raw in value['targets']:
        if not isinstance(raw, str) or not re.fullmatch(r'0x[0-9a-f]+', raw):
            raise ValueError('layout target must be a full-width hexadecimal string')
        ordered.append(int(raw, 16))
    if len(set(ordered)) != len(ordered) or not set(ordered) <= roots:
        raise ValueError('duplicate or non-manifest layout target')
    return ordered


def order_symbols(targets):
    # Never rewrite body C, guest labels, ABI metadata, or TLS-sharing groups.
    return [name for t in targets for name in
            (f'se_f_{t:x}', f'se_body_entry_body_{t:016x}', f'se_body_abi_body_{t:016x}')]


def elf_functions(path):
    f, sections, symbols, strings = load_symtab(path)
    rows = []
    for i in range(0, len(symbols), 24):
        n, info, other, section, address, size = struct.unpack_from('<IBBHQQ', symbols, i)
        if info & 15 != 2 or not section or not size:
            continue
        name = strings[n:strings.index(b'\0', n)].decode()
        rows.append((name, address, size))
    f.close()
    return sections, rows


def extent_pages(rows, page_size):
    if page_size <= 0 or page_size & (page_size - 1):
        raise ValueError('page size must be a power of two')
    pages = set()
    for name, address, size in rows:
        if size:
            pages.update(range(address // page_size, (address + size - 1) // page_size + 1))
    return pages


def layout_report(path, targets):
    sections, rows = elf_functions(path)
    names = set(order_symbols(targets))
    selected = [r for r in rows if r[0] in names]
    body = [r for r in rows if re.fullmatch(r'se_f_[0-9a-f]+', r[0])]
    return {'library_bytes': Path(path).stat().st_size,
            'sections': {s['name']: s['size'] for s in sections},
            'functions': len(rows), 'body_functions': len(body),
            'body_function_bytes': sum(r[2] for r in body),
            'selected_targets': len(targets), 'selected_functions': len(selected),
            'selected_function_bytes': sum(r[2] for r in selected),
            'extent_pages': {str(p): len(extent_pages(selected, p)) for p in (4096, 16384)},
            'all_function_extent_pages': {str(p): len(extent_pages(rows, p)) for p in (4096, 16384)},
            'scope': 'whole-function extent page envelope, not executed-page or RSS measurement'}


def sample_watch(paths):
    """Only watchdog RIP is an execution sample. Stack words are not unwound PCs."""
    counts = collections.Counter()
    sources = []
    for path in paths:
        h = hashlib.sha256()
        samples = 0
        with Path(path).open('rb') as stream:
            for raw in stream:
                h.update(raw)
                m = re.search(rb'watch (?:main|child) .*?\brip=(0x[0-9a-f]+)', raw)
                if m:
                    counts[int(m[1], 16)] += 1
                    samples += 1
        sources.append({'path': str(path), 'sha256': h.hexdigest(), 'samples': samples})
    return counts, sources


def label_roots(path, pcs):
    f, sections, symbols, strings = load_symtab(path)
    address, size = find_symbol(symbols, strings, 'records')
    f.seek(vaddr_to_offset(sections, address))
    records = f.read(size)
    roots = [struct.unpack_from('<Q', records, i)[0] for i in range(0, size, 40)]
    address, size = find_symbol(symbols, strings, 'label_addresses')
    f.seek(vaddr_to_offset(sections, address))
    labels = f.read(size)
    address, size = find_symbol(symbols, strings, 'label_owners')
    f.seek(vaddr_to_offset(sections, address))
    owners = f.read(size)
    f.close()
    # Avoid materializing millions of Python ints.
    class Labels:
        def __len__(self): return len(labels) // 8
        def __getitem__(self, i): return struct.unpack_from('<Q', labels, i * 8)[0]
    result = {}
    seq = Labels()
    for pc in pcs:
        i = bisect.bisect_left(seq, pc)
        if i < len(seq) and seq[i] == pc:
            owner = struct.unpack_from('<I', owners, i * 4)[0]
            result[pc] = roots[owner]
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--elf', required=True)
    p.add_argument('--profile', required=True)
    p.add_argument('--report', required=True)
    args = p.parse_args()
    profile = json.loads(Path(args.profile).read_text())
    report = layout_report(args.elf, [int(t, 16) for t in profile['targets']])
    Path(args.report).write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({k: v for k, v in report.items() if k != 'sections'}))


if __name__ == '__main__':
    main()
