#!/usr/bin/env python3
"""Generate a private exact-boundary LZ4 loop candidate from the pinned image.

This is a routine-specific static optimization, not a replacement LZ4 codec.
No original bytes, lifted statements, disassembly or asset payloads are emitted
into the repository. The reference and candidate use the production lift ladder.
The generated dispatcher admits the isolated decoder closure only; production
bundle integration remains a separate supervisor action.
"""
from __future__ import annotations
import argparse
from collections import deque
import hashlib
import json
from pathlib import Path
import re
import struct

from capstone import x86
from body_bundle64 import chain_limit_for, lift_target
from lift import EXTENSION_HEADERS, REGS
from newgame_closure64 import MAIN_SHA
from pe64 import Image
from savepath_original64 import named_vtable

ROOTS = (0x1415483e0, 0x141549620)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def register(ins, operand):
    if operand.type != x86.X86_OP_REG:
        return None
    value = REGS.get(ins.reg_name(operand.reg))
    return value[0] if value and value[1:] == (64, 0) else None


def copy_loop(instructions, address):
    """A structural signature; operands/widths/branches are all authenticated.

    Recognize load [offset+destination], store [destination], advance by 8,
    unsigned compare against a distinct limit, branch back. No ISA bytes are
    embedded here. Interior entry still executes the untouched translated path.
    """
    seq, pc = [], address
    for _ in range(5):
        ins = instructions.get(pc)
        if ins is None:
            return None
        seq.append(ins)
        pc += ins.size
    load, store, add, compare, branch = seq
    if [i.mnemonic for i in seq] != ['mov', 'mov', 'add', 'cmp', 'jb']:
        return None
    if any(len(i.operands) != 2 for i in seq[:4]) or len(branch.operands) != 1:
        return None
    value = register(load, load.operands[0])
    dst = register(add, add.operands[0])
    limit = register(compare, compare.operands[1])
    if None in (value, dst, limit) or register(store, store.operands[1]) != value:
        return None
    if register(compare, compare.operands[0]) != dst:
        return None
    if add.operands[1].type != x86.X86_OP_IMM or add.operands[1].imm != 8:
        return None
    if (branch.operands[0].type != x86.X86_OP_IMM or
            branch.operands[0].imm != address):
        return None
    if load.operands[1].type != x86.X86_OP_MEM or store.operands[0].type != x86.X86_OP_MEM:
        return None
    a, b = load.operands[1], store.operands[0]
    if a.size != 8 or b.size != 8:
        return None
    if any(m.segment or m.disp for m in (a.mem, b.mem)):
        return None
    if b.mem.index or b.mem.scale != 1 or REGS.get(store.reg_name(b.mem.base)) != (dst, 64, 0):
        return None
    if not a.mem.base or not a.mem.index or a.mem.scale != 1:
        return None
    terms = [REGS.get(load.reg_name(r)) for r in (a.mem.base, a.mem.index)]
    if any(t is None or t[1:] != (64, 0) for t in terms):
        return None
    terms = [t[0] for t in terms]
    if terms.count(dst) != 1:
        return None
    offset = terms[1] if terms[0] == dst else terms[0]
    if len({dst, value, limit, offset}) != 4:
        return None
    return dict(head=address, branch=branch.address, exit=pc,
                destination=dst, offset=offset, limit=limit, value=value,
                instructions=5, width=8,
                signature_sha256=digest(b''.join(bytes(i.bytes) for i in seq)))


def optimize_body(body, loops):
    if not loops:
        return body
    for row in loops:
        head, branch, end = row['head'], row['branch'], row['exit']
        label = f'L_{head:x}:\n'
        if body.count(label) != 1 or body.count(f'L_{end:x}:\n') != 1:
            raise ValueError('recognized loop label missing or duplicated')
        descriptor = ','.join(str(row[k]) for k in ('destination', 'offset', 'limit', 'value'))
        hook = (label + '{ static const SeNativeCopyLoop64 loop={' + descriptor +
                f',UINT64_C({branch:#x})}};\n'
                f'if(se_nativelib_enabled64()&&se_native_copy_loop64(c,&loop))goto L_{end:x}; }}\n')
        body = body.replace(label, hook, 1)
    return body


def generate(image, output, base_manifest=None):
    source = Path(__file__).resolve().parent
    if image.sha256 != MAIN_SHA:
        raise ValueError('pinned original GOG image required')
    if output.resolve() == source or source in output.resolve().parents:
        raise ValueError('generated proprietary output must be outside the source tree')
    identity = named_vtable(image, 0x141ac9ed0,
        '.?AVLZ4Compression@?A0xa1d9a395@@', {3: 0x1415301b0})
    ends = {lo: hi for lo, hi, _ in image.unwind_ranges()}
    starts = sorted(ends)
    chain = chain_limit_for(image, (ends, starts))
    wrapper = lift_target(image, 0x1415301b0, None, (ends, starts), chain)
    if ROOTS[0] not in wrapper.calls:
        raise ValueError('authenticated LZ4 class wrapper no longer calls decoder')
    pending, functions, headers, records = deque(ROOTS), {}, set(), []
    while pending:
        target = pending.popleft()
        if target in functions:
            continue
        if len(functions) >= 100:
            raise ValueError('isolated decoder closure budget exhausted')
        fn = lift_target(image, target, None, (ends, starts), chain)
        if fn.untranslated:
            raise ValueError(f'untranslated original decoder instruction at {target:#x}')
        body = fn.emit(multi_entry=True)
        functions[target] = (fn, body)
        headers.update(h for h, markers in EXTENSION_HEADERS.items()
                       if any(marker in body for marker in markers))
        loops = [r for pc in sorted(fn.instructions)
                 if (r := copy_loop(fn.instructions, pc))] if target in ROOTS else []
        records.append(dict(target=hex(target), source_sha256=digest(body.encode()),
            instructions=len(fn.instructions), loops=loops,
            calls=[hex(x) for x in sorted(fn.calls)],
            tails=[hex(x) for x in sorted(fn.tails)],
            unresolved_indirect=fn.indirect_calls))
        pending.extend(sorted(x for x in fn.calls | fn.tails if image.executable(x)))
    if not all(next(r for r in records if int(r['target'], 16) == t)['loops'] for t in ROOTS):
        raise ValueError('expected decoder structural signatures absent')
    if base_manifest:
        base = json.loads(base_manifest.read_text())
        by_target = {int(r['target'], 16): r for r in base['entries']}
        if base['runtime_sha256'] != digest((source/'runtime.h').read_bytes()):
            raise ValueError('base bundle runtime hash mismatch; rebuild matching candidate')
        for row in records:
            t = int(row['target'], 16)
            if t in ROOTS and (by_target[t]['image_sha256'] != MAIN_SHA or
                    by_target[t]['source_sha256'] != row['source_sha256']):
                raise ValueError('base bundle decoder source identity mismatch')
    bound, imports = bytearray(image.data), []
    for library in image.imports():
        for symbol in library['symbols']:
            thunk = 0x7001000000+16*len(imports)
            imports.append(dict(name=symbol['name'], thunk=hex(thunk)))
            struct.pack_into('<Q', bound, int(symbol['iat'], 0)-image.base, thunk)
    labels = {}
    for target, (fn, _) in sorted(functions.items(), reverse=True):
        for pc in fn.instructions:
            labels[pc] = target
    common = '#include "body_abi64.h"\n'+''.join(f'#include "{h}"\n' for h in sorted(headers))
    output.mkdir(parents=True, exist_ok=True)
    source_hashes = {}
    for variant in ('original', 'candidate'):
        text = common
        if variant == 'candidate':
            text += '''#include "nativelib_copy64.h"
#include <stdlib.h>
static int se_nativelib_enabled64(void){
 static int state=-1;
 int n=__atomic_load_n(&state,__ATOMIC_RELAXED);
 if(n<0){const char*s=getenv("SE64_NATIVE_LZ4_COPY");n=s&&s[0]=='1'&&!s[1];__atomic_store_n(&state,n,__ATOMIC_RELAXED);}
 return n;
}
'''
        for target, (fn, body) in sorted(functions.items()):
            loops = next(r['loops'] for r in records if int(r['target'], 16) == target)
            if variant == 'candidate':
                body = optimize_body(body, loops)
            body = re.sub(r'\bse_f_([0-9a-f]+)\b', rf'se_nativelib_{variant}_\1', body)
            text += body+'\n'
        text += f'\nSeReturnContinuation64 nativelib_{variant}_continuation64(void){{return se_return_host_continuation64;}}\n'
        text += f'\nint nativelib_{variant}_dispatch64(SeCpu*c,uint64_t target){{switch(target){{\n'
        for target in sorted(functions):
            text += ''.join(f'case UINT64_C({pc:#x}):\n' for pc in sorted(labels) if labels[pc] == target)
            text += f'return se_nativelib_{variant}_{target:x}(c);\n'
        text += 'default:return c->error=SE_TARGET;}}\n'
        (output/f'{variant}.c').write_text(text)
        source_hashes[variant] = digest(text.encode())
    (output/'image.bin').write_bytes(bound)
    runtime = digest((source/'runtime.h').read_bytes())
    metadata = dict(main_image_sha256=image.sha256, runtime_sha256=runtime,
        roots=[hex(x) for x in ROOTS], vtable=identity, functions=records,
        class_wrapper_calls=[hex(x) for x in sorted(wrapper.calls)],
        secondary_identity='structurally similar cross-tested decoder; no class-wrapper provenance claimed',
        generated_C_sha256=source_hashes, bound_image_sha256=digest(bound),
        imports=imports, default_enabled=False, environment='SE64_NATIVE_LZ4_COPY=1',
        source_sha256={p.name: digest(p.read_bytes()) for p in
            [source/'runtime.h', source/'body_abi64.h', source/'lift.py',
             source/'nativelib_copy64.h', source/'nativelib64.py',
             *(source/h for h in sorted(headers))]},
        original_game_or_save_executed=False)
    (output/'manifest.json').write_text(json.dumps(metadata, indent=2)+'\n')
    return metadata


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--image', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--base-manifest', type=Path)
    a = p.parse_args()
    result = generate(Image(a.image), a.output, a.base_manifest)
    print(json.dumps(dict(functions=len(result['functions']),
        loops=sum(len(r['loops']) for r in result['functions']),
        default_enabled=False, original_game_executed=False)))


if __name__ == '__main__':
    main()
