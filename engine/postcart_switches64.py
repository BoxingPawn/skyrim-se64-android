#!/usr/bin/env python3
"""Recover undeclared static switch candidates and prepare private AOT roots.

Discovery is deliberately incomplete. Only switches passing the independent
original guard/table/CFG proof qualify. Existing bundle root/label availability
is checked from the paired actual ELF, never from the root manifest alone.
No receiver resolution, original execution, or case-body equivalence is implied.
"""
from __future__ import annotations
import argparse
import copy
import hashlib
import json
from pathlib import Path
import struct

from capstone import x86
from body_bundle64 import chain_limit_for, indirect_validator_for, lift_target
from bundle_case_validate64 import prove_switch
from bundle_frontier_elf64 import load_bundle
from newgame_closure64 import MAIN_SHA
from pe64 import Image


def unwind_parents(image):
    parents = {}
    for entry in image.pe.DIRECTORY_ENTRY_EXCEPTION:
        info = getattr(entry, 'unwindinfo', None)
        if info is not None and info.Flags & 4:
            child = image.base + entry.struct.BeginAddress
            parent = image.base + info.get_chained_function_entry().struct.BeginAddress
            if child in parents and parents[child] != parent:
                raise ValueError('conflicting unwind-chain owner')
            parents[child] = parent
    return parents


def switch_fragments(fragment, site, parents):
    """Try the reported fragment, then its actual PE unwind-chain owner.

    A chained range may start between the compare/guard and table dispatch.
    This is discovery only: prove_switch still authenticates the complete
    guard, every decoded suffix entrance, table and image-base dataflow.
    Never infer an owner from address proximity or an earlier function.
    """
    root, seen = fragment, set()
    while root in parents:
        if root in seen:
            raise ValueError('unwind parent cycle')
        seen.add(root)
        root = parents[root]
    fragments = [fragment]
    if root != fragment and root <= fragment <= site and site-root <= 65536:
        fragments.append(root)
    return fragments


def recover_switches(image, graph, *, separate_terminal_cases=False, allow_wide_guard=False):
    seen, proofs, rejected = set(), [], []
    parents = unwind_parents(image)
    for row in graph['unresolved_indirect']:
        if row['kind'] != 'jmp' or row['site'] in seen:
            continue
        seen.add(row['site'])
        reported, site = int(row['function'], 0), int(row['site'], 0)
        try:
            fragments = switch_fragments(reported, site, parents)
        except ValueError as exc:
            rejected.append({'function': row['function'], 'site': row['site'],
                             'reason': type(exc).__name__+': '+str(exc)})
            continue
        for fragment in fragments:
            proof = recover_switch_at(image, fragment, site, rejected, row,
                                      separate_terminal_cases=separate_terminal_cases,
                                      allow_wide_guard=allow_wide_guard)
            if proof is not None:
                proof['reported_fragment'] = hex(reported)
                proofs.append(proof)
                break
    return {'unique_unresolved_jumps': len(seen), 'proven_switches': proofs,
            'rejected_shape_candidates': rejected}


def recover_switch_at(image, fragment, site, rejected, row, *, separate_terminal_cases=False, allow_wide_guard=False):
    """Recover one discovery hint; the independent proof is authoritative."""
    if site < fragment or site-fragment > 65536:
        return None
    jump = image.decode(site)
    if (jump.mnemonic != 'jmp' or not jump.operands
            or jump.operands[0].type != x86.X86_OP_REG or jump.operands[0].size != 8):
        return None
    # REX-prefixed JMP r8-r15 is three bytes; never truncate it to the
    # two-byte legacy-register encoding before the boundary check.
    prefix = list(image.decoder.disasm(image.read(fragment, site-fragment+jump.size), fragment))
    if (len(prefix) < 3 or prefix[-1].address != site or prefix[-1].mnemonic != 'jmp'
            or prefix[-1].operands[0].type != x86.X86_OP_REG):
        return None
    add, load = prefix[-2], prefix[-3]
    if add.mnemonic != 'add' or load.mnemonic not in ('mov', 'movsxd') or len(load.operands) != 2:
        return None
    dst, mem = load.operands
    if (dst.type != x86.X86_OP_REG or mem.type != x86.X86_OP_MEM
            or mem.size != 4 or mem.mem.scale != 4
            or not mem.mem.base or not mem.mem.index):
        return None
    # Discovery hint only. prove_switch separately recovers selector
    # aliases, checks its own bound and proves every suffix entrance.
    bound = None
    for pos in range(len(prefix)-4, -1, -1):
        if prefix[pos].mnemonic == 'ja' and pos and prefix[pos-1].mnemonic == 'cmp':
            a, b = prefix[pos-1].operands
            if a.type == x86.X86_OP_REG and b.type == x86.X86_OP_IMM and 0 <= b.imm < 4096:
                bound = b.imm
                break
    if bound is None:
        return None
    try:
        fmt = '<i' if load.mnemonic == 'movsxd' else '<I'
        targets = sorted({image.base+struct.unpack_from(fmt, image.data, mem.mem.disp+4*k)[0]
                          for k in range(bound+1)})
        # A bounded original switch may deliberately select an INT3/UD2 case.
        # Such a terminal is code, but is not a proposed executable body root.
        # Keep every original table edge in the independent CFG/base/boundary
        # proof; exclude only authenticated terminal instructions from its
        # proposed-root argument. NOP/padding remains rejected as before.
        terminal = ([t for t in targets if image.decode(t).mnemonic in ('int3', 'ud2')]
                    if separate_terminal_cases else [])
        proposed = [t for t in targets if t not in terminal]
        proof = prove_switch(image, fragment, site, proposed, allow_wide_guard=allow_wide_guard)
        if terminal:
            proof['terminal_targets'] = [hex(t) for t in terminal]
            proof['admissible_targets'] = [hex(t) for t in proposed]
        return proof
    except (AssertionError, ValueError, KeyError, struct.error) as exc:
        rejected.append({'function': row['function'], 'site': row['site'],
                         'reason': type(exc).__name__+': '+str(exc)})
    return None


def augment_tables(config, proofs):
    result = copy.deepcopy(config)
    for row in proofs:
        jumps = result['functions'].setdefault(row['fragment'], {})
        targets = sorted(set(row['targets']), key=lambda t: int(t, 0))
        previous = jumps.get(row['site'])
        if previous is not None and set(previous) != set(targets):
            raise ValueError('conflicting recovered switch '+row['site'])
        jumps[row['site']] = targets
    result['postcart_switch_discovery'] = {'static_prediction_only': True,
                                         'independent_switch_proofs': len(proofs)}
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('image', 'graph', 'tables', 'bundle', 'manifest', 'output'):
        p.add_argument('--'+name, type=Path, required=True)
    a = p.parse_args()
    if Path(__file__).resolve().parent in a.output.resolve().parents:
        raise ValueError('private output must be outside the source tree')
    im = Image(a.image)
    graph, manifest, config = (json.loads(f.read_text()) for f in (a.graph, a.manifest, a.tables))
    if im.sha256 != MAIN_SHA or graph['image_sha256'] != im.sha256 or manifest['main_image_sha256'] != im.sha256:
        raise ValueError('original image pin mismatch')
    # Validate the supplied original table pins as well as the recovered data.
    from frontier_scan64 import declared_tables
    declared_tables(config, im.sha256)
    result = recover_switches(im, graph)
    index = load_bundle(a.bundle, a.manifest)
    available = set(index['labels']) | index['roots']
    wanted = sorted({int(t, 0) for row in result['proven_switches'] for t in row['targets']}-available)
    ends = {b: e for b, e, _ in im.unwind_ranges()}
    unwind = (ends, sorted(ends))
    positive, limit = indirect_validator_for(im, unwind), chain_limit_for(im, unwind)
    accepted, rejected = [], []
    for target in wanted:
        try:
            reason = positive(target)
            if reason is not None:
                raise ValueError(reason)
            fn = lift_target(im, target, None, unwind, limit)
            if fn.untranslated:
                raise ValueError('untranslated standalone case')
            accepted.append({'target': hex(target), 'image_sha256': im.sha256,
                             'source_sha256': hashlib.sha256(fn.emit(multi_entry=True).encode()).hexdigest()})
        except (ValueError, AssertionError) as exc:
            rejected.append({'target': hex(target), 'reason': str(exc)})
    result.update(scope='static candidate admission, no original case execution',
                  image_sha256=im.sha256, manifest_sha256=hashlib.sha256(a.manifest.read_bytes()).hexdigest(),
                  graph_sha256=hashlib.sha256(a.graph.read_bytes()).hexdigest(),
                  bundle_id=manifest.get('bundle_id_sha256'), bundle_roots=len(index['roots']),
                  bundle_labels=len(index['labels']), missing_case_targets=[hex(t) for t in wanted],
                  accepted_count=len(accepted), rejected_roots=rejected)
    a.output.mkdir(parents=True, exist_ok=True)
    def write(name, data):
        (a.output/name).write_text(json.dumps(data, indent=2)+'\n')
    write('recovered-switches.json', result)
    write('tables-augmented.json', augment_tables(config, result['proven_switches']))
    proposal = {k: manifest[k] for k in ('format', 'runtime_sha256', 'main_image_sha256')}
    proposal.update(count=len(accepted), entries=accepted)
    write('validated-case-manifest.json', proposal)
    write('additional-case-roots.json', {'image_sha256': im.sha256,
                                       'functions': {row['target']: {} for row in accepted}})
    print(json.dumps({'proven_switches': len(result['proven_switches']), 'missing_targets': len(wanted),
                      'clean_lift_candidates': len(accepted), 'rejected_roots': rejected,
                      'original_execution': False}))


if __name__ == '__main__': main()
