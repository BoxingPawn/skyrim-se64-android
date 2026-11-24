"""Original redist instructions missing from the initial game-only census."""
from capstone import x86
HEADERS = {'lock_or64.h': ('se_lock_or64(',)}
def statement(fn, ins):
    ops = ins.operands
    if ins.mnemonic != 'lock or' or len(ops) != 2:
        return None
    if 0xf0 not in ins.prefix or any(p in (0xf2, 0xf3) for p in ins.prefix):
        return None
    if ops[0].type != x86.X86_OP_MEM or ops[0].size not in (1, 2, 4, 8):
        return None
    if ops[1].type not in (x86.X86_OP_REG, x86.X86_OP_IMM):
        return None
    return (f'a={fn.addr(ins,ops[0])};b={fn.value(ins,ops[1])};'
            f'if(c->error)return c->error;if(se_lock_or64(c,a,b,{ops[0].size}))return c->error;')
