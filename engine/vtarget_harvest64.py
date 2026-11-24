#!/usr/bin/env python3
"""Read-only PE64 AOT-root discovery; never rewrites an indirect call or jump.

RTTI provenance is structural (MSVC x64 image-relative COL + CHD + type name).
A slot-offset match at an indirect call is only a candidate set: it cannot prove
which dynamic receiver/vtable reaches the site. Reports keep that uncertainty.
Generated reports/configs contain private image addresses and belong outside Git.
"""
from __future__ import annotations
import argparse
import bisect
import csv
import hashlib
import json
import multiprocessing
import re
import struct
from pathlib import Path

MAIN_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'


def sections(im):
    for s in im.pe.sections:
        yield (im.base + s.VirtualAddress,
               im.base + s.VirtualAddress + min(s.Misc_VirtualSize, s.SizeOfRawData),
               s.Name.rstrip(b'\0').decode('ascii', errors='replace'), s.Characteristics)


def in_data(im, address, size, readonly=False):
    return any(lo <= address and address + size <= hi and not flags & 0x20000000
               and (not readonly or not flags & 0x80000000)
               for lo, hi, _, flags in sections(im))


def unpack(im, fmt, address):
    return struct.unpack(fmt, im.read(address, struct.calcsize(fmt)))


def col_info(im, address):
    """Validate the x64 (signature=1) COL, not a 32-bit absolute RTTI layout."""
    if not in_data(im, address, 24, True):
        return None
    signature, offset, cd_offset, type_rva, hierarchy_rva, self_rva = unpack(im, '<6I', address)
    if signature != 1 or im.base + self_rva != address:
        return None
    td, chd = im.base + type_rva, im.base + hierarchy_rva
    if not in_data(im, td, 21) or not in_data(im, chd, 16, True):
        return None
    sig, attrs, bases, array_rva = unpack(im, '<4I', chd)
    if sig != 0 or attrs & ~7 or not 1 <= bases <= 65536:
        return None
    array = im.base + array_rva
    if not in_data(im, array, bases * 4, True):
        return None
    # The first base descriptor must describe this complete type.
    first = im.base + unpack(im, '<I', array)[0]
    if not in_data(im, first, 24, True) or unpack(im, '<I', first)[0] != type_rva:
        return None
    # Bounded NUL-terminated MSVC class/struct type-descriptor name.
    name = bytearray()
    for i in range(1024):
        if not in_data(im, td + 16 + i, 1):
            return None
        b = im.read(td + 16 + i, 1)[0]
        if not b:
            break
        name.append(b)
    else:
        return None
    if not (name.startswith(b'.?AV') or name.startswith(b'.?AU')) or not name.endswith(b'@@'):
        return None
    try:
        name = name.decode('ascii')
    except UnicodeDecodeError:
        return None
    return {'col': hex(address), 'type_descriptor': hex(td), 'type': name,
            'hierarchy': hex(chd), 'offset': offset, 'cd_offset': cd_offset}


def harvest_vtables(im):
    # Scan .rdata qwords for COL references. Never treat a code pointer as a COL.
    cache, candidates = {}, {}
    for lo, hi, name, flags in sections(im):
        if name != '.rdata' or flags & (0x20000000 | 0x80000000):
            continue
        for address in range((lo + 7) & ~7, hi - 7, 8):
            value = unpack(im, '<Q', address)[0]
            if not in_data(im, value, 24, True):
                continue
            if value not in cache:
                cache[value] = col_info(im, value)
            if cache[value] is not None:
                candidates[address] = cache[value]
    result = []
    for ref, info in sorted(candidates.items()):
        slots, cursor = [], ref + 8
        # A following COL-reference qword is a hard boundary, as is any non-code
        # pointer. No fixed slot-count cap silently truncates a large vtable.
        while in_data(im, cursor, 8, True) and cursor not in candidates:
            target = unpack(im, '<Q', cursor)[0]
            if not im.executable(target):
                break
            slots.append(hex(target))
            cursor += 8
        if slots:
            result.append(dict(info, address=hex(ref + 8), slots=slots, end=hex(cursor)))
    return result


def code_references(im):
    """Linear-sweep LEA/MOV address references, explicitly candidate evidence.

    Only complete 64-bit RIP-relative LEA or MOV-immediate operands qualify.
    Decoder resynchronisation may cross embedded data: admission later uses
    the bundle's independent instruction-start validator for each target.
    """
    import capstone
    from capstone import x86
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.skipdata = True
    for lo, hi in im.code:
        for pc, size, mnemonic, operands in md.disasm_lite(im.read(lo, hi - lo), lo):
            if mnemonic not in ('lea', 'mov', 'movabs'):
                continue
            # Fast text filter avoids constructing millions of detailed objects.
            if mnemonic == 'lea' and 'rip' not in operands:
                continue
            if mnemonic != 'lea' and ', 0x' not in operands:
                continue
            try:
                ins = im.decode(pc)
            except ValueError:
                continue
            if len(ins.operands) != 2:
                continue
            dst, src = ins.operands
            if mnemonic == 'lea' and dst.size == 8 and src.type == x86.X86_OP_MEM:
                m = src.mem
                if m.base == x86.X86_REG_RIP and not m.index and not m.segment:
                    yield pc, pc + size + m.disp, 'lea-rip'
            elif src.type == x86.X86_OP_IMM and src.size == 8:
                yield pc, src.imm & ((1 << 64) - 1), 'mov-imm64'


def harvest_pointer_tables(im, references):
    tables, direct = {}, {}
    for pc, address, kind in references:
        evidence = {'pc': hex(pc), 'kind': kind, 'address': hex(address)}
        if im.executable(address):
            direct.setdefault(address, []).append(evidence)
            continue
        if address & 7 or not in_data(im, address, 8, True):
            continue
        if not im.executable(unpack(im, '<Q', address)[0]):
            continue
        start = address
        while in_data(im, start - 8, 8, True) and im.executable(unpack(im, '<Q', start - 8)[0]):
            start -= 8
        if start not in tables:
            slots, cursor = [], start
            while in_data(im, cursor, 8, True):
                target = unpack(im, '<Q', cursor)[0]
                if not im.executable(target):
                    break
                slots.append(hex(target))
                cursor += 8
            tables[start] = {'address': hex(start), 'end': hex(cursor), 'slots': slots, 'references': []}
        tables[start]['references'].append(evidence)
    # Single constant function pointers count too (callbacks, one-slot tables).
    return list(tables.values()), [{'target': hex(t), 'references': refs} for t, refs in sorted(direct.items())]


def merge_config(config, targets, image_sha):
    """Empty root maps admit bodies without inventing local jump/call edges."""
    if config.get('image_sha256', image_sha) != image_sha:
        raise ValueError('local-indirect config image pin mismatch')
    result = dict(config)
    functions = {hex(int(a, 16)): dict(jumps) for a, jumps in config.get('functions', {}).items()}
    for target in sorted(targets):
        functions.setdefault(hex(target), {})
    result['functions'] = dict(sorted(functions.items(), key=lambda kv: int(kv[0], 16)))
    result['image_sha256'] = image_sha
    metadata = dict(config.get('vtarget_harvest', {}))
    metadata.update(format=1, roots_only=True, count=len(targets), static_candidates_NOT_execution=True)
    result['vtarget_harvest'] = metadata
    return result



def bundle_label_coverage(path, manifest, wanted):
    """Stream either exact label-index layout with manifest identity checks."""
    from bundle_label_index64 import scan_label_table64
    return scan_label_table64(path, manifest['entries'], wanted)


def site_report(path, vtables, accepted):
    by_slot = {}
    for table in vtables:
        for index, raw in enumerate(table['slots']):
            t = int(raw, 16)
            if t in accepted:
                by_slot.setdefault(index * 8, set()).add(t)
    result = []
    with open(path, newline='') as f:
        for row in csv.DictReader(f, delimiter='\t'):
            if row.get('resolved_target'):
                continue
            hint = row.get('hint', '')
            # Existing audit uses mem+0xNN, with a separate kind for registers.
            m = re.fullmatch(r'mem\+(0x[0-9a-fA-F]+|[0-9]+)', hint)
            slot = int(m.group(1), 0) if m else None
            targets = by_slot.get(slot, set())
            result.append(dict(row, vtable_slot=hex(slot) if slot is not None else None,
                               candidate_targets=[hex(t) for t in sorted(targets)],
                               status='vtable-slot-candidates' if targets else 'unknown',
                               resolved=False,
                               reason='dynamic receiver/type is unproved; slot matches do not resolve the call'))
    return result


_VERIFY = {}

def verify_target(target):
    from body_bundle64 import lift_target
    ctx = _VERIFY
    try:
        fn = lift_target(ctx['image'], target, ctx['jumps'].get(target), ctx['unwind'], ctx['chain'])
        body = fn.emit(multi_entry=True)
        return {'target': hex(target), 'clean': not fn.untranslated,
                'instructions': len(fn.instructions), 'body_sha256': hashlib.sha256(body.encode()).hexdigest(),
                'untranslated': {hex(pc): reason for pc, reason in fn.untranslated.items()}}
    except Exception as e:
        return {'target': hex(target), 'clean': False, 'error': str(e)}


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--image', required=True)
    p.add_argument('--output', required=True, help='private output directory')
    p.add_argument('--local-indirect-targets', help='existing jumptable config, preserved verbatim inside functions')
    p.add_argument('--prior-bundle-manifest')
    p.add_argument('--prior-bundle-table', help='exact generated bundle_table.c; omit already dispatchable roots')
    p.add_argument('--indirect-sites', help='helgengaps indirect_calls.tsv')
    p.add_argument('--verify-lifts', choices=('new', 'non-pdata', 'all'))
    p.add_argument('--jobs', type=int, default=1)
    a = p.parse_args(argv)
    if a.jobs < 1:
        p.error('--jobs must be positive')
    if a.prior_bundle_table and not a.prior_bundle_manifest:
        p.error('--prior-bundle-table requires --prior-bundle-manifest')
    from pe64 import Image
    from body_bundle64 import indirect_validator_for, chain_limit_for, validate_harvest_config
    im = Image(a.image)
    if im.sha256 != MAIN_SHA:
        raise ValueError('pinned SkyrimSE.exe SHA-256 mismatch')
    out = Path(a.output)
    out.mkdir(parents=True, exist_ok=True)
    def write(name, data):
        (out / name).write_text(json.dumps(data, indent=2) + '\n')
    vtables = harvest_vtables(im)
    write('vtables.json', vtables)
    tables, direct = harvest_pointer_tables(im, code_references(im))
    write('pointer-tables.json', {'tables': tables, 'direct_code_references': direct})
    roots = {}
    def add(target, source):
        roots.setdefault(target, set()).add(source)
    for t in vtables:
        for raw in t['slots']:
            add(int(raw, 16), 'rtti-vtable')
    for t in tables:
        for raw in t['slots']:
            add(int(raw, 16), 'referenced-pointer-table')
    for t in direct:
        add(int(t['target'], 16), 'code-address-reference')
    pdata = {start for start, _, _ in im.unwind_ranges()}
    for t in pdata:
        add(t, 'pdata')
    ends = {s: e for s, e, _ in im.unwind_ranges()}
    unwind = ends, sorted(ends)
    validator = indirect_validator_for(im, unwind)
    from chained_table_data64 import chained_table_ranges, data_reason
    table_data = chained_table_ranges(im)
    write('chained-table-data.json', table_data)
    accepted, rejected = set(), []
    for t in sorted(roots):
        why = data_reason(t, table_data)
        if why is None:
            why = validator(t) if t not in pdata else None
        if not im.executable(t):
            why = 'not executable in pinned image'
        if why is None:
            accepted.add(t)
        else:
            rejected.append({'target': hex(t), 'sources': sorted(roots[t]), 'reason': why})
    write('rejected.json', rejected)
    config = json.loads(Path(a.local_indirect_targets).read_text()) if a.local_indirect_targets else {}
    validate_harvest_config(config, a.prior_bundle_manifest)
    conflicts = [{'target': raw, 'reason': why}
                 for raw in config.get('functions', {})
                 if (why := data_reason(int(raw, 16), table_data)) is not None]
    if conflicts:
        write('input-data-root-conflicts.json', conflicts)
        raise ValueError('existing local-indirect config contains proven table-data roots; '
                         'input is unchanged; correct those roots explicitly before harvesting')
    write('roots.json', [{'target': hex(t), 'sources': sorted(roots[t])} for t in sorted(accepted)])
    prior = set()
    previous = None
    if a.prior_bundle_manifest:
        previous = json.loads(Path(a.prior_bundle_manifest).read_text())
        if previous.get('main_image_sha256') != im.sha256:
            raise ValueError('prior bundle image pin mismatch')
        prior = {int(row['target'], 16) for row in previous['entries']}
    prior_labels = set(prior)
    coverage = None
    if a.prior_bundle_table:
        prior_labels, coverage = bundle_label_coverage(a.prior_bundle_table, previous, accepted)
    new = accepted - prior_labels
    # With a verified prior table, omit every already-dispatchable fragment.
    # Without it retain all discovered roots (including manifest roots) so the
    # output remains usable without assuming any particular previous bundle.
    emitted = new if a.prior_bundle_table else accepted
    merged = merge_config(config, emitted, im.sha256)
    if a.prior_bundle_table:
        merged['vtarget_harvest']['required_prior_manifest_sha256'] = hashlib.sha256(Path(a.prior_bundle_manifest).read_bytes()).hexdigest()
        merged['vtarget_harvest']['prior_table'] = coverage
    write('local-indirect-targets.json', merged)
    write('new-roots.json', [hex(t) for t in sorted(new)])
    report = {'image_sha256': im.sha256, 'vtables': len(vtables),
              'vtable_slots': sum(len(t['slots']) for t in vtables),
              'pointer_tables': len(tables), 'direct_code_references': len(direct),
              'pdata_starts': len(pdata), 'accepted_roots': len(accepted), 'rejected_roots': len(rejected),
              'roots_by_source': {s: sum(s in kinds for t, kinds in roots.items() if t in accepted)
                                  for s in ('rtti-vtable', 'referenced-pointer-table', 'code-address-reference', 'pdata')},
              'prior_manifest_roots': len(prior), 'new_roots_not_in_prior_manifest': len(accepted - prior),
              'already_dispatchable': len(accepted & prior_labels),
              'new_body_roots': len(new), 'emitted_harvest_roots': len(emitted),
              'prior_table': coverage,
              'new_body_roots_basis': 'exact prior roots + labels' if a.prior_bundle_table else 'prior manifest roots only',
              'execution_coverage': False, 'changes_lift_semantics': False,
              'chained_table_data_proofs': len(table_data)}
    if a.indirect_sites:
        sites = site_report(a.indirect_sites, vtables, accepted)
        write('indirect-sites.json', sites)
        report['indirect_sites'] = {'total': len(sites), 'resolved': 0,
                                  'with_vtable_slot_candidates': sum(bool(s['candidate_targets']) for s in sites),
                                  'without_vtable_slot_candidates': sum(not s['candidate_targets'] for s in sites),
                                  'still_unknown_dynamic_receiver': len(sites)}
    write('report.json', report)
    print(json.dumps(report), flush=True)
    if a.verify_lifts:
        todo = new if a.verify_lifts == 'new' else accepted - pdata if a.verify_lifts == 'non-pdata' else accepted
        jumps = {int(fn, 16): {int(pc, 16): [int(t, 16) for t in ts] for pc, ts in js.items()}
                 for fn, js in merged['functions'].items() if js}
        _VERIFY.update(image=im, unwind=unwind, chain=chain_limit_for(im, unwind), jumps=jumps)
        counts = {'targets': len(todo), 'clean': 0, 'failures': 0}
        failures = []
        with (out / 'lift-check.jsonl').open('w') as f:
            def consume(rows):
                for row in rows:
                    f.write(json.dumps(row) + '\n')
                    counts['clean' if row['clean'] else 'failures'] += 1
                    if not row['clean']:
                        failures.append(row)
                    if (counts['clean'] + counts['failures']) % 1000 == 0:
                        f.flush()
                        print(json.dumps({'lift_progress': counts}), flush=True)
            if a.jobs == 1:
                consume(map(verify_target, sorted(todo)))
            else:
                with multiprocessing.get_context('fork').Pool(a.jobs) as pool:
                    consume(pool.imap(verify_target, sorted(todo), chunksize=16))
        report['lift_verification'] = counts
        write('lift-failures.json', failures)
        # A second ready-to-use config removes only newly contributed roots
        # proven unclean. Every excluded root stays in the failure ledger.
        # Existing jump declarations and previous bundle entries are untouched.
        blocked = {int(row['target'], 16) for row in failures}
        clean_config = merge_config(config, emitted - blocked, im.sha256)
        clean_config['vtarget_harvest'].update(merged['vtarget_harvest'])
        clean_config['vtarget_harvest']['count'] = len(emitted - blocked)
        clean_config['vtarget_harvest']['excluded_unclean_roots'] = [hex(t) for t in sorted(emitted & blocked)]
        write('local-indirect-targets-clean.json', clean_config)
        report['clean_emitted_harvest_roots'] = len(emitted - blocked)
        report['excluded_unclean_roots'] = len(emitted & blocked)
        write('report.json', report)
        print(json.dumps({'lift_verification': counts}), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
