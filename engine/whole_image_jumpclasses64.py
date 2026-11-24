#!/usr/bin/env python3
"""Independently recheck alternate JMP mnemonics over every executable interval.

The primary bounded-RVA proof handles near JMP only. Far or prefixed candidates
must remain explicit in the census even when they cannot be admitted by it.
No original bytes or operands are written, and no candidate is executed.
"""
import argparse
from bisect import bisect_right
from collections import Counter
import json
from pathlib import Path
import capstone
from capstone import x86
from pe64 import Image
from newgame_closure64 import MAIN_SHA


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    if Path(__file__).resolve().parent in args.output.resolve().parents:
        raise ValueError('output must remain private')
    image = Image(args.image)
    if image.sha256 != MAIN_SHA:
        raise ValueError('original image identity mismatch')
    ranges = sorted(image.unwind_ranges())
    starts = [r[0] for r in ranges]
    decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    decoder.skipdata = True
    near, alternate, scanned = set(), [], 0
    for lo, hi in image.code:
        cuts = sorted({lo, hi} | {p for a,b,_ in ranges for p in (a,b) if lo < p < hi})
        for begin, end in zip(cuts, cuts[1:]):
            scanned += end-begin
            for address, size, mnemonic, _ in decoder.disasm_lite(image.read(begin, end-begin), begin):
                if mnemonic.split()[-1:] not in (['jmp'], ['ljmp']):
                    continue
                ins = image.decode(address)
                if not ins.operands or ins.operands[0].type not in (x86.X86_OP_REG, x86.X86_OP_MEM):
                    continue
                if mnemonic == 'jmp':
                    near.add(hex(address))
                    continue
                index = bisect_right(starts, address)-1
                owner = starts[index] if index >= 0 and address < ranges[index][1] else None
                alternate.append({'site': hex(address), 'mnemonic': mnemonic,
                                  'operand_bytes': ins.operands[0].size,
                                  'unwind_owner': hex(owner) if owner is not None else None,
                                  'admitted': False,
                                  'reason': 'outside bounded near-JMP/RVA proof profile; no selector, immutable table, CFG or segment-state proof'})
    primary = json.loads((args.output/'whole-image-jumps.json').read_text())
    if near != {r['site'] for r in primary['unresolved_indirect']}:
        raise ValueError('independent near-JMP census differs')
    report = {'pass': True, 'image_sha256': image.sha256,
              'executable_bytes_swept': scanned,
              'near_jump_candidates_independently_equal': len(near),
              'alternate_indirect_jump_candidates': alternate,
              'alternate_mnemonics': dict(Counter(r['mnemonic'] for r in alternate)),
              'all_indirect_jump_candidates_including_far': len(near)+len(alternate),
              'additional_admitted_roots': 0,
              'scope': 'independent complete executable-interval mnemonic audit; discovery only, no execution or new target proof'}
    (args.output/'alternate-jump-census.json').write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps(report))


if __name__ == '__main__':
    main()
