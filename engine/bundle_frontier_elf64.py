#!/usr/bin/env python3
"""Audit known frontier guest targets against a shipped AOT body bundle.

Android cannot JIT: any guest target that is neither a bundle root entry nor an
instruction label of a bundled body is a hard device stop
(body_bundle_unknown_stop64). This tool is READ-ONLY evidence: it never rebuilds
or modifies a bundle. It reads the shipped ARM64 bundle .so itself, because the
generated src/bundle_table.c is not retained with the release:

  - the .symtab local symbols locate `records[]` (one SeBodyBundleRecord64 per
    manifest entry, first field = u64 root target) and `addresses[]` (the
    complete sorted label index used by se_body_bundle_find_label64);
    split label_addresses[]/label_owners[] is also supported;
  - manifest.json is the independent root list; the tool refuses to continue
    when the record targets and the manifest entries disagree;
  - every manifest root must appear in the label index (generated-table
    invariant); the tool verifies it rather than assuming it.

Classification per queried target:
  root_entry   - exact bundle root (se_body_bundle_find64 dispatchable)
  label_only   - interior instruction label of a bundled body
                 (se_body_bundle_find_label64 dispatchable)
  missing      - neither; a hard device stop

Missing targets get the nearest label/root and a *candidate* reason heuristic
(jump-table case block, whole function absent from the root set, unsupported
lift); it is a hint for root's diagnosis, never a coverage or execution claim.
"""
import argparse
import json
import struct
import sys
from pathlib import Path

GUEST_IMAGE_LO = 0x140000000
GUEST_IMAGE_HI = 0x144000000


def load_symtab(path):
    """Parse ELF64 section headers and return (sections, symtab, strtab)."""
    f = open(path, 'rb')
    hdr = f.read(64)
    if hdr[:4] != b'\x7fELF' or hdr[4] != 2 or hdr[5] != 1:
        raise ValueError('not an ELF64 little-endian file')
    e_shoff = struct.unpack_from('<Q', hdr, 40)[0]
    e_shentsize = struct.unpack_from('<H', hdr, 58)[0]
    e_shnum = struct.unpack_from('<H', hdr, 60)[0]
    e_shstrndx = struct.unpack_from('<H', hdr, 62)[0]
    f.seek(e_shoff + e_shstrndx * e_shentsize)
    sh = struct.unpack('<IIQQQQIIQQ', f.read(64))
    f.seek(sh[4])
    shstr = f.read(sh[5])
    secs = []
    for i in range(e_shnum):
        f.seek(e_shoff + i * e_shentsize)
        s = struct.unpack('<IIQQQQIIQQ', f.read(64))
        name_end = shstr.index(b'\0', s[0])
        secs.append({'name': shstr[s[0]:name_end].decode(), 'type': s[1],
                     'addr': s[3], 'off': s[4], 'size': s[5], 'entsize': s[9]})
    sym_sec = next(s for s in secs if s['name'] == '.symtab')
    str_sec = next(s for s in secs if s['name'] == '.strtab')
    f.seek(sym_sec['off'])
    symtab = f.read(sym_sec['size'])
    f.seek(str_sec['off'])
    strtab = f.read(str_sec['size'])
    return f, secs, symtab, strtab


def find_symbol(symtab, strtab, name):
    n = len(symtab) // 24
    for i in range(n):
        st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from('<IBBHQQ', symtab, i * 24)
        end = strtab.index(b'\0', st_name)
        if strtab[st_name:end].decode() == name:
            return st_value, st_size
    raise ValueError(f'symbol {name!r} not found in .symtab')


def vaddr_to_offset(secs, vaddr):
    for s in secs:
        if s['type'] != 8 and s['addr'] and s['addr'] <= vaddr < s['addr'] + s['size']:
            return s['off'] + (vaddr - s['addr'])
    raise ValueError(f'vaddr {vaddr:#x} not backed by any loaded section')


def load_bundle(so_path, manifest_path):
    f, secs, symtab, strtab = load_symtab(so_path)
    records_addr, records_size = find_symbol(symtab, strtab, 'records')
    if records_size % 40:
        raise ValueError('records[] size is not a multiple of SeBodyBundleRecord64 (40 B)')
    record_count = records_size // 40
    # SeBodyBundleRecord64: {u64 target; const char* image; const char* source; abi; entry}
    f.seek(vaddr_to_offset(secs, records_addr))
    raw = f.read(records_size)
    roots = [struct.unpack_from('<Q', raw, i * 40)[0] for i in range(record_count)]
    try:
        addresses_addr, addresses_size = find_symbol(symtab, strtab, 'addresses')
    except ValueError:
        addresses_addr, addresses_size = find_symbol(symtab, strtab, 'label_addresses')
        owners_addr, owners_size = find_symbol(symtab, strtab, 'label_owners')
        if addresses_size % 8 or owners_size != addresses_size // 8 * 4:
            raise ValueError('split label address/owner sizes disagree')
        label_count = addresses_size // 8
        f.seek(vaddr_to_offset(secs, addresses_addr)); raw=f.read(addresses_size)
        labels=list(struct.unpack('<'+'Q'*label_count,raw))
        f.seek(vaddr_to_offset(secs, owners_addr)); raw=f.read(owners_size)
        owners=struct.unpack('<'+'I'*label_count,raw)
        if any(owner >= record_count for owner in owners):
            raise ValueError('split label record owner outside records')
        layout='split-u64-address-u32-owner'
    else:
        if addresses_size % 16:
            raise ValueError('addresses[] size is not a multiple of {u64,record*} (16 B)')
        label_count = addresses_size // 16
        f.seek(vaddr_to_offset(secs, addresses_addr)); raw=f.read(addresses_size)
        labels=[struct.unpack_from('<Q',raw,i*16)[0] for i in range(label_count)]
        owners=[struct.unpack_from('<Q',raw,i*16+8)[0] for i in range(label_count)]
        if any(owner < records_addr or owner >= records_addr+records_size or (owner-records_addr)%40 for owner in owners):
            raise ValueError('pointer label record owner outside records')
        layout='pointer'
    f.close()
    if labels != sorted(set(labels)):
        raise ValueError('label index is not ascending; not the generated find_label64 table')
    metadata = json.loads(Path(manifest_path).read_text())
    manifest_roots = [int(row['target'], 0) for row in metadata['entries']]
    if sorted(roots) != sorted(manifest_roots):
        raise ValueError('records[] targets and manifest entries differ; wrong pairing')
    roots_set = set(roots)
    if not roots_set <= set(labels):
        missing = sorted(roots_set - set(labels))[:8]
        raise ValueError(f'generated-table invariant broken: roots missing from the label index: {[hex(t) for t in missing]}')
    return {'roots': roots_set, 'labels': labels, 'roots_list': sorted(roots_set),
            'label_count': label_count, 'layout':layout, 'manifest_count': len(manifest_roots),
            'runtime_sha256': metadata.get('runtime_sha256')}


def nearest_below(sorted_values, target):
    lo, hi = 0, len(sorted_values)
    while lo < hi:
        mid = (lo + hi) // 2
        if sorted_values[mid] <= target:
            lo = mid + 1
        else:
            hi = mid
    return (lo - 1, sorted_values[lo - 1]) if lo else (None, None)


def reason(target, labels, roots, lift_failures):
    if target in lift_failures:
        return lift_failures[target]
    idx, near = nearest_below(labels, target)
    delta = target - near if near is not None else None
    if delta is not None and delta <= 0x1000:
        return ('interior entry inside a bundled body region that the lifter '
                f'did not emit as a label (candidate: MSVC switch jump-table '
                f'case block or cross-range jcc target missing from the '
                f'local-indirect config; nearest label {near:#x} +{delta:#x})')
    return ('no bundled body near the target (candidate: whole function '
            'absent from the root set - chained .pdata fragment, vtable-only '
            'or direct-call-only leaf never swept into local-indirect config)')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--so', type=Path, required=True, help='shipped libse64bodybundle-arm64.so (read-only)')
    p.add_argument('--manifest', type=Path, required=True, help='matching bundle manifest.json')
    p.add_argument('--targets', type=Path, required=True,
                   help='input list: one "0xTARGET|source|note" line per audited target')
    p.add_argument('--lift-failures', type=Path,
                   help='bundle build-report.json with the lift_failures list')
    p.add_argument('--json-out', type=Path)
    args = p.parse_args()

    lift_failures = {}
    if args.lift_failures:
        report = json.loads(args.lift_failures.read_text())
        for row in report.get('lift_failures', []):
            lift_failures[int(row['target'], 0)] = row['reason']

    bundle = load_bundle(args.so, args.manifest)
    roots, labels = bundle['roots'], bundle['labels']

    entries = []
    for line in args.targets.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        parts = line.split('|')
        target = int(parts[0], 16)
        source = parts[1] if len(parts) > 1 else 'unknown'
        note = parts[2] if len(parts) > 2 else ''
        if not GUEST_IMAGE_LO <= target < GUEST_IMAGE_HI:
            raise ValueError(f'{target:#x} is outside the guest main image range')
        _, near_label = nearest_below(labels, target)
        _, near_root = nearest_below(bundle['roots_list'], target)
        status = 'root_entry' if target in roots else ('label_only' if near_label == target else 'missing')
        entries.append({
            'target': hex(target), 'source': source, 'note': note, 'status': status,
            'nearest_label': hex(near_label) if near_label is not None else None,
            'label_delta': target - near_label if near_label is not None else None,
            'nearest_root': hex(near_root) if near_root is not None else None,
            'root_delta': target - near_root if near_root is not None else None,
            'likely_reason': None if status != 'missing' else reason(target, labels, roots, lift_failures),
        })

    missing = [e for e in entries if e['status'] == 'missing']
    result = {
        'scope': 'static bundle-index audit; no execution, no rebuild, no coverage claim',
        'bundle_so': str(args.so),
        'bundle_manifest': str(args.manifest),
        'bundle_roots': len(roots),
        'bundle_labels': bundle['label_count'],
        'label_index_layout': bundle['layout'],
        'runtime_sha256': bundle['runtime_sha256'],
        'audited_targets': len(entries),
        'root_entry_count': sum(1 for e in entries if e['status'] == 'root_entry'),
        'label_only_count': sum(1 for e in entries if e['status'] == 'label_only'),
        'missing_count': len(missing),
        'missing': missing,
        'entries': entries,
    }
    text = json.dumps(result, indent=2) + '\n'
    if args.json_out:
        args.json_out.write_text(text)
    sys.stdout.write(text)


if __name__ == '__main__':
    main()
