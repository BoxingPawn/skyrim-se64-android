#!/usr/bin/env python3
"""Bounded, metadata-only call graph for predicting SE64 frontiers.

Direct CFG edges and declared local jump tables are distinguished from code
address takes. The latter are registration candidates, never resolved calls.
No proprietary bytes or operand strings are written. Outputs belong outside
the source repository. Static reachability is not execution or coverage.
"""
from __future__ import annotations
import argparse
from bisect import bisect_right
from collections import Counter, deque
import hashlib
import json
from pathlib import Path
import re

from capstone import x86
from pe64 import Image
from lift import Function, Unsupported
from newgame_closure64 import MAIN_SHA


def distances(roots, edges, allowed):
    """Unweighted shortest paths; preserve site and edge kind as evidence."""
    adjacency = {}
    for edge in edges:
        if edge['kind'] in allowed:
            adjacency.setdefault(edge['from'], []).append(edge)
    found = {r: {'depth': 0, 'parent': None, 'site': None, 'kind': 'seed'} for r in roots}
    pending = deque(roots)
    while pending:
        parent = pending.popleft()
        for edge in adjacency.get(parent, ()):
            target = edge['to']
            if target not in found:
                found[target] = {'depth': found[parent]['depth'] + 1,
                                 'parent': parent, 'site': edge['site'], 'kind': edge['kind']}
                pending.append(target)
    return found


def chain(paths, target):
    result = []
    while target is not None and target in paths:
        result.append(dict(target=target, **paths[target]))
        target = paths[target]['parent']
    return list(reversed(result))


def declared_tables(config, expected_sha):
    pins = [config[k] for k in ('original_image_sha256', 'image_sha256') if k in config]
    if not pins or any(pin != expected_sha for pin in pins):
        raise ValueError('jump-table image SHA mismatch')
    sites = {}
    for root, table in config['functions'].items():
        for site, targets in table.items():
            parsed = tuple(sorted({int(t, 0) for t in targets}))
            key = int(site, 0)
            if key in sites and sites[key] != parsed:
                raise ValueError('conflicting jump-table site '+site)
            sites[key] = parsed
    return sites


def inspect(image, roots, tables, max_functions=24000, depth_limit=12, max_ins=4096,
            follow_address_takes=False, progress=None, virtual_tables=None):
    bounds = {lo: hi for lo, hi, _ in image.unwind_ranges()}
    starts = sorted(bounds)
    imports = {int(s['iat'], 16): d['dll']+'!'+s['name']
               for d in image.imports() for s in d['symbols']}
    dummy = Function.__new__(Function)
    dummy.tails = set()
    dummy.local_indirect_targets = {}
    dummy.instructions = {}
    funcs, edges, import_sites, indirect, failures, limits, takes = {}, [], [], [], [], [], []
    switches = []
    visited_sites, support_cache = set(), {}
    pending = deque((root, 0) for root in roots)
    queued = set(roots)
    virtual_tables = virtual_tables or {}

    def import_of(ins):
        ops = ins.operands
        if not ops:
            return None
        op = ops[0]
        if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP and not op.mem.index:
            return imports.get(ins.address + ins.size + op.mem.disp)
        if op.type == x86.X86_OP_IMM and image.executable(op.imm):
            try:
                target = image.decode(op.imm)
                if target.mnemonic.split()[-1] == 'jmp' and target.operands:
                    o = target.operands[0]
                    if o.type == x86.X86_OP_MEM and o.mem.base == x86.X86_REG_RIP and not o.mem.index:
                        return imports.get(target.address + target.size + o.mem.disp)
            except ValueError:
                pass
        return None

    while pending and len(funcs) < max_functions:
        root, depth = pending.popleft()
        i = bisect_right(starts, root)-1
        owner = starts[i] if i >= 0 and root < bounds[starts[i]] else None
        floor = owner if owner is not None else root
        nxt_start = starts[i+1] if i+1 < len(starts) else root+8192
        end = bounds[owner] if owner is not None else min(root+8192, nxt_start)
        funcs[hex(root)] = {'scan_depth': depth, 'end': hex(end),
                            'pdata_owner': hex(owner) if owner is not None else None}
        blocks, seen = [root], set()

        def edge(target, pc, kind, **metadata):
            if not image.executable(target):
                limits.append({'function': hex(root), 'site': hex(pc), 'target': hex(target),
                               'reason': 'outside executable image'})
                return
            edges.append({'from': hex(root), 'site': hex(pc), 'to': hex(target), 'kind': kind, **metadata})
            if target not in queued and depth < depth_limit:
                queued.add(target)
                pending.append((target, depth+1))

        while blocks:
            pc = blocks.pop()
            while floor <= pc < end and pc not in seen:
                if len(seen) >= max_ins:
                    limits.append({'function': hex(root), 'site': hex(pc), 'reason': 'instruction budget'})
                    blocks.clear()
                    break
                try:
                    ins = image.decode(pc)
                except ValueError:
                    limits.append({'function': hex(root), 'site': hex(pc), 'reason': 'decode failure'})
                    break
                seen.add(pc)
                visited_sites.add(pc)
                m = ins.mnemonic.split()[-1]
                ops = ins.operands
                nxt = pc+ins.size
                # Support is checked at real entry-anchored CFG sites. Do not
                # call an instruction accepted merely because its mnemonic is.
                key = (ins.mnemonic, ins.op_str, ins.addr_size, tuple(ins.prefix))
                if key not in support_cache:
                    try:
                        code = dummy.statement(ins)
                        clean = re.sub(r'/\*.*?\*/', '', code, flags=re.S).strip().lstrip('{').strip()
                        status = ('explicit_stop' if clean.startswith('return c->error=SE_TARGET;')
                                  else 'intentional_trap' if clean.startswith('return c->error=SE_TRAP;')
                                  else 'emitted')
                    except Unsupported:
                        status = 'untranslated'
                    support_cache[key] = status
                status = support_cache[key]
                if status != 'emitted' and not (m == 'jmp' and pc in tables):
                    failures.append({'function': hex(root), 'site': hex(pc), 'mnemonic': ins.mnemonic,
                                     'status': status})
                if m in ('call', 'jmp'):
                    name = import_of(ins)
                    if name:
                        import_sites.append({'function': hex(root), 'site': hex(pc), 'name': name})
                    elif ops and ops[0].type == x86.X86_OP_IMM:
                        t = ops[0].imm
                        if m == 'jmp' and floor <= t < end:
                            blocks.append(t)
                        else:
                            edge(t, pc, 'direct_call' if m == 'call' else 'direct_tail')
                    elif m == 'jmp' and pc in tables:
                        switches.append({'function': hex(root), 'site': hex(pc),
                                         'targets': [hex(t) for t in tables[pc]]})
                        for target in tables[pc]:
                            if floor <= target < end:
                                blocks.append(target)
                            else:
                                edge(target, pc, 'declared_jump_table')
                    else:
                        slot = None
                        if ops and ops[0].type == x86.X86_OP_MEM and not ops[0].mem.index:
                            slot = ops[0].mem.disp
                        indirect.append({'function': hex(root), 'site': hex(pc), 'kind': m,
                                         'byte_offset_candidate': slot,
                                         'receiver_type': 'unknown'})
                    if m == 'jmp':
                        break
                elif m.startswith('j') or m.startswith('loop'):
                    if ops and ops[0].type == x86.X86_OP_IMM:
                        t = ops[0].imm
                        if floor <= t < end:
                            blocks.append(t)
                        else:
                            edge(t, pc, 'conditional_tail')
                elif m in ('ret', 'retf', 'retn', 'iretq', 'iretd', 'ud2', 'int3', 'hlt'):
                    break
                elif m in ('lea', 'mov', 'movabs') and len(ops) == 2:
                    t = None
                    if ops[1].type == x86.X86_OP_IMM and ops[0].size == 8:
                        t = ops[1].imm
                    elif m == 'lea' and ops[1].type == x86.X86_OP_MEM and ops[1].mem.base == x86.X86_REG_RIP and not ops[1].mem.index and ops[0].size == 8:
                        t = nxt+ops[1].mem.disp
                    if t is not None:
                        takes.append({'function': hex(root), 'site': hex(pc), 'target': hex(t),
                                      'executable': image.executable(t)})
                        if follow_address_takes and image.executable(t):
                            edge(t, pc, 'address_take_candidate')
                        if t in virtual_tables:
                            for slot, target in enumerate(virtual_tables[t]):
                                edge(target, pc, 'vtable_registration_candidate',
                                     vtable=hex(t), slot=slot, receiver_resolved=False)
                pc = nxt
                if pc == end:
                    # End-of-pdata fall-through is a possible fragment edge,
                    # not an implicit return; keep the next instruction visible.
                    edge(pc, ins.address, 'boundary_fallthrough')
        funcs[hex(root)]['instructions'] = len(seen)
        if progress and len(funcs) % 1000 == 0:
            progress(len(funcs), len(pending), len(visited_sites))
    return {'roots': [hex(x) for x in roots], 'functions': funcs, 'edges': edges,
            'import_sites': import_sites, 'unresolved_indirect': indirect,
            'declared_switch_sites': switches,
            'lifter_sites': failures, 'limits': limits, 'address_takes': takes,
            'scanned_functions': len(funcs), 'unique_instruction_sites': len(visited_sites),
            'pending_candidates': len(pending), 'depth_limit': depth_limit,
            'depth_limited_functions': sum(v['scan_depth'] == depth_limit for v in funcs.values()),
            'max_functions': max_functions, 'max_instructions_per_body': max_ins,
            'follow_address_takes': follow_address_takes,
            'virtual_tables_supplied': len(virtual_tables),
            'static_prediction_only': True, 'execution_coverage': False}


def checked_vtables(image, inventory):
    """Verify slot pointers against original bytes; do not infer receivers."""
    import struct
    if inventory.get('image_sha256') != image.sha256:
        raise ValueError('vtable image SHA mismatch')
    result = {}
    for row in inventory['vtables']:
        address = int(row['address'], 0)
        slots = tuple(int(t, 0) for t in row['slots'])
        if address in result or address & 7 or not slots:
            raise ValueError('duplicate, unaligned or empty vtable')
        for i, target in enumerate(slots):
            if not image.executable(target) or struct.unpack('<Q', image.read(address+8*i, 8))[0] != target:
                raise ValueError('vtable slot original-image mismatch')
        result[address] = slots
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('image', type=Path)
    p.add_argument('--root', action='append', type=lambda x: int(x, 0), required=True)
    p.add_argument('--tables', type=Path)
    p.add_argument('--vtables', type=Path, help='pinned RTTI harvest; registration candidates only')
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--max-functions', type=int, default=24000)
    p.add_argument('--depth', type=int, default=12)
    p.add_argument('--max-instructions', type=int, default=4096)
    p.add_argument('--follow-address-takes', action='store_true')
    a = p.parse_args()
    image = Image(a.image)
    if image.sha256 != MAIN_SHA:
        raise ValueError('original image SHA mismatch')
    tables = declared_tables(json.loads(a.tables.read_text()), MAIN_SHA) if a.tables else {}
    vt = checked_vtables(image, json.loads(a.vtables.read_text())) if a.vtables else {}
    result = inspect(image, a.root, tables, a.max_functions, a.depth, a.max_instructions,
                     a.follow_address_takes,
                     lambda f, q, i: print(f'functions={f} pending={q} sites={i}', flush=True), vt)
    result['image_sha256'] = image.sha256
    result['tool_sha256'] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    result['tables_sha256'] = hashlib.sha256(a.tables.read_bytes()).hexdigest() if a.tables else None
    result['vtables_sha256'] = hashlib.sha256(a.vtables.read_bytes()).hexdigest() if a.vtables else None
    result['source_sha256'] = {f.name: hashlib.sha256(f.read_bytes()).hexdigest()
                               for f in sorted(Path(__file__).parent.glob('lift*.py'))}
    a.out.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps({k: result[k] for k in ('scanned_functions', 'unique_instruction_sites',
                                            'pending_candidates', 'depth_limited_functions')}))


if __name__ == '__main__':
    main()
