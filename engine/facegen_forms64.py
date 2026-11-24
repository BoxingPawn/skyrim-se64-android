#!/usr/bin/env python3
"""Rewalk exact bounded graph PCs and inventory SIMD forms, never coverage.

The unique-PC total must match the independently retained graph before any
negative form finding can be published. Original encodings stay in memory.
Accepted forms describe source emission, not all MXCSR/FP input semantics.
"""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
from capstone import x86
from frontier_scan64 import declared_tables
from lift import Function, Unsupported
from newgame_closure64 import MAIN_SHA
from pe64 import Image
from simd_form_census64 import is_simd, operand_sig


def inventory(image, graph, tables):
    visited, forms, support = set(), {}, {}
    dummy = Function.__new__(Function)
    dummy.tails, dummy.local_indirect_targets, dummy.instructions = set(), {}, {}
    for root, meta in graph['functions'].items():
        root, end = int(root, 0), int(meta['end'], 0)
        floor = int(meta['pdata_owner'], 0) if meta['pdata_owner'] else root
        pending, seen = [root], set()
        while pending:
            pc = pending.pop()
            while floor <= pc < end and pc not in seen:
                if len(seen) >= graph['max_instructions_per_body']:
                    pending.clear()
                    break
                ins = image.decode(pc)
                seen.add(pc)
                fresh = pc not in visited
                visited.add(pc)
                if fresh and is_simd(ins):
                    sig = tuple(operand_sig(ins, op) for op in ins.operands)
                    exact = (ins.mnemonic, ins.op_str, ins.addr_size, tuple(ins.prefix))
                    if exact not in support:
                        try:
                            statement = dummy.statement(ins)
                            clean = re.sub(r'/\*.*?\*/', '', statement, flags=re.S).strip().lstrip('{').strip()
                            status = ('explicit_stop' if clean.startswith('return c->error=SE_TARGET;') else
                                      'intentional_trap' if clean.startswith('return c->error=SE_TRAP;') else 'emitted')
                        except Unsupported:
                            status = 'untranslated'
                        support[exact] = status
                    status = support[exact]
                    # Immediate/register/address restrictions can differ within
                    # one operand shape. Check every distinct exact instruction
                    # and retain separate rows if their emission statuses differ.
                    key = (ins.mnemonic, sig, ins.addr_size, tuple(ins.prefix), status)
                    if key not in forms:
                        forms[key] = {'mnemonic': ins.mnemonic, 'operands': sig,
                                      'address_size': ins.addr_size, 'prefixes': list(ins.prefix),
                                      'status': status, 'unique_sites': 0, 'example_sites': []}
                    row = forms[key]
                    row['unique_sites'] += 1
                    if len(row['example_sites']) < 4:
                        row['example_sites'].append(hex(pc))
                mnemonic, operands = ins.mnemonic.split()[-1], ins.operands
                if mnemonic == 'jmp':
                    if operands and operands[0].type == x86.X86_OP_IMM:
                        target = operands[0].imm
                        if floor <= target < end:
                            pending.append(target)
                    elif pc in tables:
                        pending.extend(t for t in tables[pc] if floor <= t < end)
                    break
                if mnemonic.startswith('j') or mnemonic.startswith('loop'):
                    if operands and operands[0].type == x86.X86_OP_IMM:
                        target = operands[0].imm
                        if floor <= target < end:
                            pending.append(target)
                elif mnemonic in ('ret','retf','retn','iretq','iretd','ud2','int3','hlt'):
                    break
                pc += ins.size
        if 'instructions' in meta and len(seen) != meta['instructions']:
            raise ValueError('per-body graph PC count mismatch at '+hex(root))
    if len(visited) != graph['unique_instruction_sites']:
        raise ValueError(f'CFG rewalk PC count mismatch: {len(visited)} != {graph["unique_instruction_sites"]}')
    return {'matched_unique_graph_pcs': len(visited), 'forms': list(forms.values()),
            'status_counts': dict(Counter(r['status'] for r in forms.values())),
            'unique_simd_sites': sum(r['unique_sites'] for r in forms.values()),
            'emission_is_not_instruction_oracle_or_execution': True}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('image','graph','tables','output'):
        p.add_argument('--'+name, type=Path, required=True)
    a = p.parse_args()
    graph = json.loads(a.graph.read_text())
    image = Image(a.image)
    if image.sha256 != MAIN_SHA or graph['image_sha256'] != image.sha256:
        raise ValueError('original image pin mismatch')
    if hashlib.sha256(a.tables.read_bytes()).hexdigest() != graph['tables_sha256']:
        raise ValueError('graph/table pin mismatch')
    for name, digest in graph['source_sha256'].items():
        if hashlib.sha256((Path(__file__).parent/name).read_bytes()).hexdigest() != digest:
            raise ValueError('stale lifter source: '+name)
    output = a.output.resolve()
    source = Path(__file__).resolve().parent
    if output == source or source in output.parents:
        raise ValueError('keep analysis output outside the source repository')
    tables = declared_tables(json.loads(a.tables.read_text()), image.sha256)
    result = inventory(image, graph, tables)
    result.update(image_sha256=image.sha256, graph_sha256=hashlib.sha256(a.graph.read_bytes()).hexdigest(),
                  tool_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                  lifter_source_sha256=graph['source_sha256'])
    a.output.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps({k:v for k,v in result.items() if k != 'forms'}))


if __name__ == '__main__':
    main()
