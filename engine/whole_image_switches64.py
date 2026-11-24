#!/usr/bin/env python3
"""Enumerate whole-image indirect jumps, then apply strict switch admission.

This is a discovery census, never code coverage. Linear sweeps are candidates;
only the separate original guard/table/CFG/base/boundary proof admits roots.
Private reports may contain addresses, never original instruction bytes.
"""
from __future__ import annotations
import argparse
from bisect import bisect_right
from collections import Counter
import hashlib
import json
from pathlib import Path

import capstone
from capstone import x86
from pe64 import Image
from newgame_closure64 import MAIN_SHA
from postcart_switches64 import recover_switches


def sweep(image, progress=None):
    ranges = sorted(image.unwind_ranges())
    starts = [r[0] for r in ranges]
    # Restart decoding at every authenticated unwind boundary. Also sweep all
    # executable gaps so leaf code is not silently omitted from the census.
    intervals = []
    for lo, hi in image.code:
        cuts = sorted({lo, hi} | {p for a,b,_ in ranges for p in (a,b) if lo < p < hi})
        intervals.extend(zip(cuts, cuts[1:]))
    decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    decoder.skipdata = True
    jumps, classes, skipped, instructions = [], Counter(), 0, 0
    seen = set()
    for count, (lo, hi) in enumerate(intervals):
        owner_index = bisect_right(starts, lo)-1
        owner = (ranges[owner_index][0] if owner_index >= 0 and lo < ranges[owner_index][1] else lo)
        for address, size, mnemonic, operands in decoder.disasm_lite(image.read(lo, hi-lo), lo):
            if mnemonic == '.byte':
                skipped += size
                continue
            instructions += 1
            if mnemonic != 'jmp' or operands.startswith('0x') or address in seen:
                continue
            seen.add(address)
            ins = image.decode(address)
            op = ins.operands[0]
            kind = ('register64' if op.type == x86.X86_OP_REG and op.size == 8 else
                    'memory_rip' if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP else
                    'memory_indexed' if op.type == x86.X86_OP_MEM and op.mem.index else
                    'memory_other' if op.type == x86.X86_OP_MEM else 'other')
            classes[kind] += 1
            jumps.append({'function': hex(owner), 'site': hex(address), 'kind': 'jmp',
                          'indirect_class': kind, 'discovery': 'unwind-boundary-or-gap-linear-sweep'})
        if progress and count % 20000 == 0:
            progress(count, len(intervals), len(jumps))
    return {'image_sha256': image.sha256, 'unresolved_indirect': jumps,
            'census': {'executable_bytes': sum(b-a for a,b in image.code),
                       'swept_bytes': sum(b-a for a,b in intervals),
                       'intervals': len(intervals), 'decoded_instruction_candidates': instructions,
                       'undecodable_bytes': skipped, 'indirect_classes': dict(classes),
                       'unwind_ranges': len(ranges), 'execution_coverage': False,
                       'other_classes': 'all memory/register jump classes enumerated; only independently proved bounded RVA tables admitted'}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--separate-terminal-cases', action='store_true',
                        help='prove original trap edges without proposing them as body roots')
    args = parser.parse_args()
    if Path(__file__).resolve().parent in args.output.resolve().parents:
        raise ValueError('output must remain private, outside source')
    image = Image(args.image)
    if image.sha256 != MAIN_SHA:
        raise ValueError('original image identity mismatch')
    args.output.mkdir(parents=True, exist_ok=True)
    graph = sweep(image, lambda n,total,j: print(json.dumps({'intervals':n,'total':total,'jumps':j}), flush=True))
    (args.output/'whole-image-jumps.json').write_text(json.dumps(graph, indent=2)+'\n')
    result = recover_switches(image, graph, separate_terminal_cases=args.separate_terminal_cases)
    result['census'] = graph['census']
    result['image_sha256'] = image.sha256
    (args.output/'whole-image-switch-proofs.json').write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps({'complete_executable_sweep':graph['census']['swept_bytes']==graph['census']['executable_bytes'],
                      'classes':graph['census']['indirect_classes'],
                      'proven_switches':len(result['proven_switches']),
                      'rejected_shape_candidates':len(result['rejected_shape_candidates'])}),flush=True)


if __name__ == '__main__':
    main()
