#!/usr/bin/env python3
"""Restore the pinned original switch map omitted by the optimized root harvest.

Writes private address metadata only. Does not add case blocks as function roots,
change runtime declarations, or relax the harvest's required-prior-manifest pin.
"""
import argparse
import copy
import json
import struct
from pathlib import Path
from body_bundle64 import MAIN_SHA, validate_harvest_config

ROOT = 0x1410c5600
JUMP = 0x1410c561d
TABLE = 0x1410c5808
END = 0x1410c5807
MISSING = 0x1410c575f


def original_targets(image):
    from capstone import x86
    if image.sha256 != MAIN_SHA or image.base != 0x140000000:
        raise ValueError('original image identity mismatch')
    # Independently decode the guard and each operand of the original table walk.
    pcs = [ROOT, ROOT+3, ROOT+9, ROOT+12, ROOT+19, ROOT+26, JUMP]
    ins = [image.decode(pc) for pc in pcs]
    if [q.mnemonic for q in ins] != ['cmp','ja','movsxd','lea','mov','add','jmp']:
        raise ValueError('switch instruction shape mismatch')
    cmp, guard, extend, base, load, add, jump = ins
    reg = lambda q, i, name: q.operands[i].type == x86.X86_OP_REG and q.reg_name(q.operands[i].reg) == name
    if not (reg(cmp,0,'ecx') and cmp.operands[1].imm == 62 and guard.operands[0].imm == 0x1410c57ff
            and reg(extend,0,'rax') and reg(extend,1,'ecx') and reg(base,0,'rdx')
            and base.operands[1].mem.base == x86.X86_REG_RIP
            and base.address + base.size + base.operands[1].mem.disp == image.base
            and reg(load,0,'ecx') and load.operands[1].type == x86.X86_OP_MEM
            and load.operands[1].mem.base == x86.X86_REG_RDX
            and load.operands[1].mem.index == x86.X86_REG_RAX
            and load.operands[1].mem.scale == 4
            and image.base + load.operands[1].mem.disp == TABLE
            and reg(add,0,'rcx') and reg(add,1,'rdx') and reg(jump,0,'rcx')):
        raise ValueError('switch operands mismatch')
    targets = [image.base + x for x in struct.unpack('<63I',image.read(TABLE,63*4))]
    if MISSING not in targets or any(not ROOT <= t < END or not image.executable(t) for t in targets):
        raise ValueError('invalid switch case target')
    for t in set(targets):
        image.decode(t)
    return targets


def merge_config(config, targets):
    result = copy.deepcopy(config)
    maps = result.setdefault('functions',{}).setdefault(hex(ROOT),{})
    previous = maps.get(hex(JUMP))
    values = [hex(t) for t in sorted(set(targets))]
    if previous is not None and set(previous) != set(values):
        raise ValueError('conflicting original switch map')
    if hex(MISSING) in result['functions']:
        raise ValueError('case block must not become a fake function root')
    maps[hex(JUMP)] = values
    result['bundle25_switch_overlay'] = {'root':hex(ROOT),'jump':hex(JUMP),
        'table':hex(TABLE),'entries':len(targets),'unique_targets':len(values),
        'required_interior_label':hex(MISSING),'image_sha256':MAIN_SHA}
    return result


def main():
    from pe64 import Image
    p=argparse.ArgumentParser(description=__doc__)
    for name in ['image','base-config','prior-manifest','output']:
        p.add_argument('--'+name,required=True,type=Path)
    a=p.parse_args(); config=json.loads(a.base_config.read_text())
    validate_harvest_config(config,a.prior_manifest)
    targets=original_targets(Image(a.image))
    result=merge_config(config,targets)
    a.output.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result['bundle25_switch_overlay']))

if __name__=='__main__':main()
