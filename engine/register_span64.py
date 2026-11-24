"""Guarded local-GPR spans, with exact ordinary-path fallback.

Only decoded non-faulting GPR operations are admitted. No text pattern can
turn a memory/helper/extension operation into a supposedly pure operation.
Canonical Function.emit() is unchanged unless explicitly requested.
"""
from capstone import x86

ARITH = 0x8d5
CF = 1


def _reg(fn, ins, op):
    if op.type != x86.X86_OP_REG:
        raise ValueError('not a GPR')
    return fn.reg(ins, op)


def _source(fn, ins, op):
    from lift import constant
    if op.type == x86.X86_OP_IMM:
        return constant(op.imm), set()
    i, bits, shift = _reg(fn, ins, op)
    mask = (1 << bits) - 1
    value = f'se_rr{i}'
    if shift:
        value = f'({value}>>{shift})'
    if bits != 64:
        value = f'({value}&{constant(mask)})'
    return value, {i}


def _write(fn, ins, op, value):
    from lift import constant
    i, bits, shift = _reg(fn, ins, op)
    if bits == 64:
        return f'se_rr{i}=({value});', {i}
    mask = (1 << bits) - 1
    value = f'(({value})&{constant(mask)})'
    if bits == 32:
        return f'se_rr{i}={value};', {i}
    return f'se_rr{i}=(se_rr{i}&{constant(~(mask << shift))})|({value}<<{shift});', {i}


def _operation(fn, ins, live=ARITH):
    """Return (C, accessed GPR indices, flag-write mask), or reject."""
    from lift import constant
    n, ops = ins.mnemonic, ins.operands
    if any(p in (0xf0, 0xf2, 0xf3) for p in ins.prefix):
        raise ValueError('LOCK/REP')
    regs = set()
    def read(op):
        value, used = _source(fn, ins, op); regs.update(used)
        return value
    def write(op, value):
        code, used = _write(fn, ins, op, value); regs.update(used)
        return code
    if n in ('mov', 'movabs', 'movzx', 'movsx', 'movsxd') and len(ops) == 2:
        value = read(ops[1])
        if n in ('movsx', 'movsxd'):
            bits = ops[1].size * 8
            value = f'((({value})^{constant(1 << (bits-1))})-{constant(1 << (bits-1))})'
        code = write(ops[0], value)
        return code, regs, 0
    if n == 'lea' and len(ops) == 2 and ops[1].type == x86.X86_OP_MEM:
        # LEA does not access memory, and FS/GS bases are architecturally ignored.
        terms = [constant(ops[1].mem.disp)]
        for reg, scale in ((ops[1].mem.base, 1), (ops[1].mem.index, ops[1].mem.scale)):
            if not reg:
                continue
            name = ins.reg_name(reg)
            if name == 'rip':
                terms.append(constant(ins.address + ins.size))
            else:
                from lift import REGS
                i, bits, shift = REGS[name]
                if bits not in (32, 64) or shift:
                    raise ValueError('LEA address')
                regs.add(i)
                value = f'se_rr{i}' if bits == 64 else f'(uint64_t)(uint32_t)se_rr{i}'
                terms.append(f'({value}*{scale})')
        value = '(' + '+'.join(terms) + ')'
        if ins.addr_size == 4:
            value = f'(uint64_t)(uint32_t){value}'
        code = write(ops[0], value)
        return code, regs, 0
    if n == 'nop':
        return ';', regs, 0
    if n in ('not', 'bswap') and len(ops) == 1:
        value = read(ops[0])
        if n == 'not':
            value = f'~({value})'
        elif ops[0].size in (4, 8):
            value = f'(uint64_t)__builtin_bswap{ops[0].size*8}(({"uint32_t" if ops[0].size==4 else "uint64_t"})({value}))'
        else:
            raise ValueError('BSWAP width')
        code = write(ops[0], value)
        return code, regs, 0
    if n in ('add', 'sub', 'and', 'or', 'xor', 'cmp', 'test') and len(ops) == 2:
        a, b = read(ops[0]), read(ops[1])
        kind = 0 if n == 'add' else 1 if n in ('sub', 'cmp') else 2
        code = f'se_ra={a};se_rb={b};'
        if kind == 2:
            operator={'and':'&','or':'|','xor':'^','test':'&'}[n]
            code += f'se_ra=se_ra{operator}se_rb;'
        code += f'se_rv=se_register_span_alu64(&se_rf,&se_rd,se_ra,se_rb,{ops[0].size*8},{kind},{constant(live)});'
        if n not in ('cmp', 'test'):
            code += write(ops[0], 'se_rv')
        return code, regs, ARITH
    if n in ('neg', 'inc', 'dec') and len(ops) == 1:
        a = read(ops[0]); kind = dict(neg=1, inc=3, dec=4)[n]
        left, right = ('0', a) if n == 'neg' else (a, '1')
        code = f'se_ra={left};se_rb={right};se_rv=se_register_span_alu64(&se_rf,&se_rd,se_ra,se_rb,{ops[0].size*8},{kind},{constant(live)});'
        code += write(ops[0], 'se_rv')
        return code, regs, ARITH if n == 'neg' else ARITH & ~CF
    raise ValueError('not a pure register instruction')


def plan_register_spans64(fn, minimum=3, maximum=32):
    """Non-overlapping contiguous pure runs; all original labels are retained."""
    from lift import Unsupported
    spans = {}; run = []
    def flush():
        if len(run) >= minimum:
            spans[run[0]] = tuple(run)
        run.clear()
    for pc, ins in sorted(fn.instructions.items()):
        if run and run[-1] + fn.instructions[run[-1]].size != pc:
            flush()
        try:
            if pc in fn.prefix_stops or pc in fn.untranslated:
                raise ValueError('explicit stop')
            # Validate canonical semantics first, then whitelist the pure lowering.
            fn.statement(ins)
            _operation(fn, ins)
        except (ValueError, KeyError, Unsupported):
            flush(); continue
        run.append(pc)
        if len(run) == maximum:
            flush()
    flush()
    return spans


def emit_register_span64(fn, pcs):
    from lift import constant
    live = ARITH; operations = []; regs = set(); writers = []
    for pc in reversed(pcs):
        ins = fn.instructions[pc]
        _, _, written = _operation(fn, ins)
        code, used, _ = _operation(fn, ins, live & written)
        live &= ~written
        operations.append(code); regs.update(used)
        # Loading unchanged GPRs is harmless; only actual destinations are spilled.
        if ins.mnemonic not in ('cmp', 'test', 'nop'):
            writers.append(fn.reg(ins, ins.operands[0])[0])
    next_pc = pcs[-1] + fn.instructions[pcs[-1]].size
    lines = [f'if(se_register_span_ready64(c,{len(pcs)})){{',
             'uint64_t se_rf=c->flags,se_rd=c->defined_flags,se_ra,se_rb,se_rv;']
    lines += [f'uint64_t se_rr{i}=c->r[{i}];' for i in sorted(regs)]
    lines += list(reversed(operations))
    lines += [f'c->r[{i}]=se_rr{i};' for i in sorted(set(writers))]
    lines += ['c->flags=se_rf;c->defined_flags=se_rd;',
              f'c->steps+={len(pcs)};c->rip={constant(pcs[-1])};']
    return lines, next_pc
