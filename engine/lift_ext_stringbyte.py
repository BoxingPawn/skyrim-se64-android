"""Plain CMPSB/STOSB/LODSB (no REP, 64-bit addressing): the non-x87 gap of the
RVA 0x0800000-0x0c00000 pdata lift sweep (cmpsb 5 sites, stosb/lodsb 1 each).

Only the fixed-register canonical forms are claimed: addr_size==8, no F2/F3
prefix, no segment override, base RSI/RDI, no index, no displacement. REP
variants (distinct capstone mnemonics), 32-bit address size, segmented and
displaced forms stay explicit stops of the base lifter. Semantics live in
string_byte64.h; contract: check_stringbyte64.c against Unicorn x86-64 gold
prepared by stringbyte_cases64.py."""
from capstone import x86

HEADERS = {'string_byte64.h': ('se_cmpsb64(', 'se_stosb64(', 'se_lodsb64(')}


def statement(fn, ins):
    n = ins.mnemonic
    if n not in ('cmpsb', 'stosb', 'lodsb'):
        return None
    if ins.addr_size != 8 or any(p in (0xf2, 0xf3) for p in ins.prefix):
        return None
    ops = ins.operands

    def fixed_mem(op, base):
        m = op.mem
        return (op.type == x86.X86_OP_MEM and op.size == 1 and not m.segment
                and m.base and ins.reg_name(m.base) == base
                and not m.index and not m.disp)

    def fixed_al(op):
        return op.type == x86.X86_OP_REG and ins.reg_name(op.reg) == 'al'

    if n == 'cmpsb' and len(ops) == 2 and fixed_mem(ops[0], 'rsi') and fixed_mem(ops[1], 'rdi'):
        return 'if(se_cmpsb64(c))return c->error;'
    if (n == 'stosb' and ops and fixed_mem(ops[0], 'rdi')
            and (len(ops) == 1 or (len(ops) == 2 and fixed_al(ops[1])))):
        return 'if(se_stosb64(c))return c->error;'
    if (n == 'lodsb' and ops and fixed_mem(ops[-1], 'rsi')
            and (len(ops) == 1 or (len(ops) == 2 and fixed_al(ops[0])))):
        return 'if(se_lodsb64(c))return c->error;'
    return None
