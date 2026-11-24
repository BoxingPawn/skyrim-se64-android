"""Conservative direct-backedge PAUSE-loop discovery, not execution coverage.

Addresses must be decoded instruction boundaries in the same recovered body.
Only bounded, contiguous loops without returns/indirect jumps are selected.
Calls are permitted: real lock backoff loops commonly call Sleep. The hook
does not replace or bypass those calls. No guest bytes or Windows-visible
state are rewritten.
"""
from capstone import x86


def pause_loops64(instructions, max_bytes=256):
    loops = []
    for branch in instructions.values():
        if not (branch.mnemonic.startswith('j') or branch.mnemonic in ('loop', 'loope', 'loopne')):
            continue
        ops = branch.operands
        if len(ops) != 1 or ops[0].type != x86.X86_OP_IMM:
            continue
        lo, hi = ops[0].imm, branch.address + branch.size
        if not lo < branch.address or hi - lo > max_bytes:
            continue
        body, pc = [], lo
        while pc < hi and pc in instructions:
            ins = instructions[pc]
            body.append(ins)
            pc += ins.size
        if pc != hi:
            continue
        if any(i.mnemonic.startswith(('ret', 'bnd', 'int', 'sys')) or
               (i.mnemonic.startswith('j') and (len(i.operands) != 1 or i.operands[0].type != x86.X86_OP_IMM))
               for i in body):
            continue
        pauses = [i.address for i in body if i.mnemonic == 'pause']
        if pauses:
            loops.append({'begin': lo, 'end': hi, 'backedge': branch.address,
                          'pauses': pauses, 'instructions': len(body),
                          'has_memory_operand': any(o.type == x86.X86_OP_MEM for i in body for o in i.operands),
                          'has_lock': any(0xf0 in i.prefix for i in body)})
    return loops


def loop_pause_sites64(instructions):
    return {site for loop in pause_loops64(instructions) for site in loop['pauses']}
