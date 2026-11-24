"""Exact MOVMSKPD register form seen in the main-loop dependency census."""
from capstone import x86

HEADERS = {'movmskpd64.h': ('se_movmskpd64(',)}


def statement(fn, ins):
    if ins.mnemonic != 'movmskpd' or len(ins.operands) != 2:
        return None
    dst, src = ins.operands
    if dst.type != x86.X86_OP_REG or dst.size != 4:
        return None
    xmm = fn.xmm(ins, src)
    if not xmm:
        return None
    return fn.put(ins, dst, f'se_movmskpd64({xmm})')
