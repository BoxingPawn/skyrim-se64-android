#!/usr/bin/env python3
"""Authenticate bounded RaceSexMenu registration candidates, never execution.

Only the exact name-constructor / frame object / R8 callback / [rax+8]
registration sequence is admitted. The sequence establishes address-taking
and argument association, not the dynamic registrar's identity or invocation.
No proprietary instructions or original data are serialized.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
from capstone import x86
from newgame_closure64 import MAIN_SHA
from pe64 import Image

ENTRY = 0x1409535b0
NAME_CONSTRUCTOR = 0x140fbcca0


def reg(ins, operand, name):
    return operand.type == x86.X86_OP_REG and ins.reg_name(operand.reg) == name


def mem(ins, operand, base, disp=None):
    return (operand.type == x86.X86_OP_MEM and
            ins.reg_name(operand.mem.base) == base and not operand.mem.index and
            (disp is None or operand.mem.disp == disp))


def lea(ins, dest, base):
    return (ins.mnemonic == 'lea' and len(ins.operands) == 2 and
            reg(ins, ins.operands[0], dest) and ins.operands[0].size == 8 and
            mem(ins, ins.operands[1], base) and ins.addr_size == 8)


def rip_target(ins):
    return ins.address + ins.size + ins.operands[1].mem.disp


def ascii_name(image, address):
    raw = bytearray()
    for i in range(65):
        byte = image.read(address+i, 1)[0]
        if not byte:
            break
        if not (65 <= byte <= 90 or 97 <= byte <= 122 or 48 <= byte <= 57 or byte == 95):
            raise ValueError('callback name outside declared ASCII identifier profile')
        raw.append(byte)
    else:
        raise ValueError('unterminated callback name')
    if not raw:
        raise ValueError('empty callback name')
    return raw.decode('ascii')


def registrations(image, entry, end, name_constructor=NAME_CONSTRUCTOR):
    if not image.executable(entry) or not 0 < end-entry <= 8192:
        raise ValueError('unbounded registration function')
    instructions = list(image.decoder.disasm(image.read(entry, end-entry), entry))
    if not instructions or instructions[-1].address+instructions[-1].size != end:
        raise ValueError('incomplete registration decode')
    branch_targets = {op.imm for ins in instructions if ins.mnemonic.startswith('j')
                      for op in ins.operands if op.type == x86.X86_OP_IMM}
    rows = []
    for i, call in enumerate(instructions):
        if (i < 2 or call.mnemonic != 'call' or len(call.operands) != 1 or
                call.operands[0].type != x86.X86_OP_IMM or
                call.operands[0].imm != name_constructor):
            continue
        name, frame = instructions[i-2:i]
        if not lea(name, 'rdx', 'rip') or not lea(frame, 'rcx', 'rbp'):
            raise ValueError('unrecognized name constructor arguments')
        j = i+1
        while j < len(instructions) and instructions[j].mnemonic == 'nop':
            j += 1
        seq = instructions[j:j+5]
        if len(seq) != 5:
            raise ValueError('truncated callback registration')
        load, target, argument, receiver, register = seq
        if not (load.mnemonic == 'mov' and len(load.operands) == 2 and
                reg(load, load.operands[0], 'rax') and load.operands[0].size == 8 and
                mem(load, load.operands[1], 'rdi', 0) and load.operands[1].size == 8 and
                lea(target, 'r8', 'rip') and lea(argument, 'rdx', 'rbp') and
                argument.operands[1].mem.disp == frame.operands[1].mem.disp and
                receiver.mnemonic == 'mov' and len(receiver.operands) == 2 and
                reg(receiver, receiver.operands[0], 'rcx') and
                reg(receiver, receiver.operands[1], 'rdi') and
                receiver.operands[0].size == receiver.operands[1].size == 8 and
                register.mnemonic == 'call' and len(register.operands) == 1 and
                mem(register, register.operands[0], 'rax', 8)):
            raise ValueError('unrecognized callback registration sequence')
        if any(name.address < t <= register.address for t in branch_targets):
            raise ValueError('alternate direct entrance into registration sequence')
        address = rip_target(target)
        if not image.executable(address):
            raise ValueError('nonexecutable callback candidate')
        image.decode(address)
        rows.append({'name': ascii_name(image, rip_target(name)),
                     'target': hex(address), 'registration_site': hex(register.address),
                     'name_constructor_site': hex(call.address),
                     'address_take_site': hex(target.address),
                     'selection': 'original name/callback argument association; invocation unproved'})
    if not rows or len({r['name'] for r in rows}) != len(rows):
        raise ValueError('missing or duplicate named registrations')
    return rows


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--image', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    a = p.parse_args()
    image = Image(a.image)
    if image.sha256 != MAIN_SHA:
        raise ValueError('original image pin mismatch')
    ends = {start: end for start, end, _ in image.unwind_ranges()}
    result = {'image_sha256': image.sha256, 'entry': hex(ENTRY),
              'static_only': True, 'original_execution': False,
              'source_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'rows': registrations(image, ENTRY, ends[ENTRY])}
    a.out.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps({'registrations': len(result['rows']),
                      'names': [r['name'] for r in result['rows']]}))


if __name__ == '__main__':
    main()
