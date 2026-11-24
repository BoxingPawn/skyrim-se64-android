"""Emit a relocation-free private AOT label index; public record ABI unchanged.

Separate integer arrays avoid one native pointer relocation and four bytes of
padding per decoded label. Lowest-root ownership, sorted full64 addresses and
exact-match-only lookup are identical to the historical pointer table.
"""
from __future__ import annotations


def emit_label_index64(entries):
    roots = [e['target'] for e in entries]
    if roots != sorted(set(roots)):
        raise ValueError('label index requires unique ascending record roots')
    if len(entries) > (1 << 32):
        raise ValueError('label owner does not fit uint32_t')
    owners = {}
    for index, entry in enumerate(entries):
        for address in entry['labels']:
            if not isinstance(address, int) or not 0 <= address < (1 << 64):
                raise ValueError('label address does not fit uint64_t')
            owners.setdefault(address, index)
    ordered = sorted(owners.items())
    count = len(ordered)
    # A one-element sentinel keeps empty synthetic indexes valid ISO C. The
    # explicit logical count keeps the sentinel from ever becoming a match.
    table = ['static const uint64_t label_addresses[] = {']
    table += [','.join(f'UINT64_C(0x{a:x})' for a, _ in ordered[i:i+8])+','
              for i in range(0, count, 8)] if count else ['UINT64_C(0),']
    table += ['};', 'static const uint32_t label_owners[] = {']
    table += [','.join(f'UINT32_C({owner})' for _, owner in ordered[i:i+16])+','
              for i in range(0, count, 16)] if count else ['UINT32_C(0),']
    table += ['};',
        'const SeBodyBundleRecord64 *se_body_bundle_find_label64(uint64_t address){'
        f'size_t lo=0,hi=UINT64_C({count});'
        'while(lo<hi){size_t mid=lo+(hi-lo)/2;'
        'if(label_addresses[mid]<address)lo=mid+1;else hi=mid;}'
        f'return lo<UINT64_C({count})&&label_addresses[lo]==address?'
        '&records[label_owners[lo]]:0;}',
        f'size_t se_body_bundle_label_count64(void){{return UINT64_C({count});}}']
    return table, dict(layout='split-u64-address-u32-owner', labels=count,
                       index_payload_bytes=count*12, historical_pointer_payload_bytes=count*16,
                       native_pointer_relocations_avoided=count)


def scan_label_table64(path, records, wanted=None):
    """Stream either table layout, pinned to manifest records; no PE required.

    wanted=None retains all labels; a set retains only wanted hits, so the
    vtable harvester still need not hold a multi-million-label index in RAM.
    """
    import hashlib
    import re
    roots = {int(r['target'], 0) for r in records}
    hits, root_labels = set(), set()
    mode = None
    count = labels = owner_count = 0
    previous = -1
    seen = set()
    layout = None
    digest = hashlib.sha256()
    with open(path, 'rb') as source:
        for raw in source:
            digest.update(raw)
            line = raw.decode('ascii').strip()
            kind = None
            if re.fullmatch(r'(?:static const SeBodyBundleRecord64 )?records\[\]\s*=\s*\{', line):
                kind = 'records'
            elif line == 'static const SeBodyBundleAddress64 addresses[] = {':
                kind = 'addresses'
            elif line == 'static const uint64_t label_addresses[] = {':
                kind = 'label_addresses'
            elif line == 'static const uint32_t label_owners[] = {':
                kind = 'label_owners'
            if kind:
                if mode is not None or kind in seen:
                    raise ValueError('duplicate or nested bundle table')
                if kind != 'records' and ('records' not in seen or count != len(records)):
                    raise ValueError('bundle records/manifest count mismatch')
                if kind in ('addresses', 'label_addresses'):
                    if layout is not None:
                        raise ValueError('duplicate label index layouts')
                    layout = 'pointer' if kind == 'addresses' else 'split-u64-address-u32-owner'
                if kind == 'label_owners' and layout != 'split-u64-address-u32-owner':
                    raise ValueError('owners precede split address index')
                mode = kind
                seen.add(kind)
                continue
            if line == '};':
                mode = None
                continue
            if mode == 'records':
                match = re.fullmatch(r'\{UINT64_C\(0x([0-9a-f]+)\),"([0-9a-f]{64})","([0-9a-f]{64})",[^,]+,[^,]+\},', line)
                if not match or count >= len(records):
                    raise ValueError('malformed bundle record')
                expected = records[count]
                if (int(match[1], 16), match[2], match[3]) != (int(expected['target'], 0), expected['image_sha256'], expected['source_sha256']):
                    raise ValueError('bundle table/manifest record identity mismatch')
                count += 1
            elif mode in ('addresses', 'label_addresses'):
                if mode == 'addresses':
                    match = re.fullmatch(r'\{UINT64_C\(0x([0-9a-f]+)\),&records\[([0-9]+)\]\},', line)
                    if not match or int(match[2]) >= len(records):
                        raise ValueError('malformed bundle label or invalid record owner')
                    values = [int(match[1], 16)]
                else:
                    if not re.fullmatch(r'(?:UINT64_C\(0x[0-9a-f]+\),)+', line):
                        raise ValueError('malformed split label addresses')
                    values = [int(value, 16) for value in re.findall(r'UINT64_C\(0x([0-9a-f]+)\)', line)]
                for address in values:
                    if address <= previous or address >= 1 << 64:
                        raise ValueError('unsorted or oversized bundle label')
                    previous = address
                    labels += 1
                    if wanted is None or address in wanted:
                        hits.add(address)
                    if address in roots:
                        root_labels.add(address)
            elif mode == 'label_owners':
                if not re.fullmatch(r'(?:UINT32_C\([0-9]+\),)+', line):
                    raise ValueError('malformed split label owners')
                for value in re.findall(r'UINT32_C\(([0-9]+)\)', line):
                    if int(value) >= len(records):
                        raise ValueError('invalid split label record owner')
                    owner_count += 1
    if (mode is not None or 'records' not in seen or layout is None or count != len(records)
            or not labels or root_labels != roots
            or (layout != 'pointer' and owner_count != labels)):
        raise ValueError('incomplete bundle table or label owner count mismatch')
    return hits, dict(sha256=digest.hexdigest(), labels=labels, records=count, layout=layout)
