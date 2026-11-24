"""SQRTSD xmm, xmm/m64: low lane = sqrt(source low double), destination high lane unchanged.
Source is read (and may fault) before any destination or MXCSR change; se_fp_sqrt64 stops
with SE_TRAP only for raised unmasked exceptions or reserved MXCSR bits. check_sqrtsd64.c compares against
native x86 SQRTSD including MXCSR flags."""
from capstone import x86
from lift import Unsupported

HEADERS = {'sqrt64_ext.h': ['se_fp_sqrt64(']}


def statement(fn, ins):
    if ins.mnemonic != 'sqrtsd' or len(ins.operands) != 2:
        return None
    dst = fn.xmm(ins, ins.operands[0])
    if not dst:
        raise Unsupported('SQRTSD destination')
    source = ins.operands[1]
    reg = fn.xmm(ins, source)
    if reg:
        read = f'a=se_lane({reg},0,8);'
    elif source.type == x86.X86_OP_MEM and source.size in (8, 16):
        read = f'a=se_load(c,{fn.addr(ins, source)},8);if(c->error)return c->error;'
    else:
        raise Unsupported('SQRTSD source')
    return read + f'if(se_fp_sqrt64(c,a,&t))return c->error;se_setlane({dst},0,8,t);'
