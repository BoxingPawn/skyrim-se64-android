"""Unprefixed XADD r/m8/16/32/64,r8/16/32/64 (non-LOCK).

The remaining linear-census byte form at 0x140c01a55 also appears in the
entry-anchored direct CFG of its containing pdata range; that is static
reachability, not proof it executes. Old LOCK forms stay with their existing
atomic providers. All operands/address are captured before aliasing writes;
source receives old destination, destination receives the sum (including
same-register operands). Memory permissions fault before flags/registers/stores.
Flags are ADD's CF/PF/AF/ZF/SF/OF, all other flags preserved.
"""
from capstone import x86


def statement(fn, ins):
    n, ops = ins.mnemonic, ins.operands
    if n != 'xadd' or len(ops) != 2 or any(p in (0xf0, 0xf2, 0xf3) for p in ins.prefix):
        return None
    dst, src = ops
    if src.type != x86.X86_OP_REG or dst.type not in (x86.X86_OP_MEM, x86.X86_OP_REG):
        return None
    if dst.size not in (1, 2, 4, 8) or dst.size != src.size:
        return None
    bits = dst.size * 8
    source = fn.value(ins, src)
    if dst.type == x86.X86_OP_REG:
        return (f'a={fn.value(ins, dst)};b={source};t=se_add(c,a,b,{bits});'
                + fn.put(ins, src, 'a') + fn.put(ins, dst, 't'))
    # One checked writable span, like the existing LOCK helpers, but ordinary
    # little-endian load/store: no atomicity is claimed for a non-LOCK XADD.
    return (f'uint8_t*p=se_ptr(c,{fn.addr(ins, dst)},{dst.size},1);if(!p)return c->error;'
            f'a=0;for(unsigned j=0;j<{dst.size};++j)a|=(uint64_t)p[j]<<(j*8);'
            f'b={source};t=se_add(c,a,b,{bits});'
            f'for(unsigned j=0;j<{dst.size};++j)p[j]=(uint8_t)(t>>(j*8));'
            + fn.put(ins, src, 'a'))
