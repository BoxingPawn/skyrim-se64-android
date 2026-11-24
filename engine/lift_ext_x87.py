"""x87 FPU lifting: every mnemonic form in the original-image census
(.work/agents/se64-glm-x87lift/analysis/x87_sites.tsv). Exact extF80 semantics via
x87_64.h (vendored softfloat, 8086-SSE specialization). Explicit stops: x87 environment
save/restore (FPU instruction/data pointers are not modeled) and f2xm1 (transcendental,
not portable bit-exact). Verified against native x86 by check_x87_64.c (fxsave/fxrstor)."""
import re
from capstone import x86

HEADERS = {'x87_64.h': ('se_x87_',)}

OPS = {'add': 'SE_X87_ADD', 'sub': 'SE_X87_SUB', 'subr': 'SE_X87_SUBR',
       'mul': 'SE_X87_MUL', 'div': 'SE_X87_DIV', 'divr': 'SE_X87_DIVR'}
CMOV = {'fcmovb': 1, 'fcmovbe': 2, 'fcmove': 3, 'fcmovnb': 4, 'fcmovnbe': 5,
        'fcmovne': 6, 'fcmovu': 7, 'fcmovnu': 8}
ENV_STOP = ('fnsave', 'frstor', 'fnstenv', 'fldenv', 'fstenv', 'fsave', 'fldcw', 'fnstcw')


def _regs(op_str):
    """st register indices in Intel operand order: 'st' -> 0, 'st(k)' -> k."""
    out = []
    for tok in op_str.replace(',', ' ').split():
        m = re.fullmatch(r'st\((\d)\)', tok)
        out.append(int(m.group(1)) if m else 0 if tok == 'st' else -1)
    return [i for i in out if i >= 0]


def statement(fn, ins):
    n = ins.mnemonic.lower()
    if n in ('wait', 'fwait', 'fnop'):
        return '; /* no pending unmasked x87 exception in this model */'
    if n in ENV_STOP or n in ('fxsave', 'fxrstor', 'xsave', 'xrstor'):
        return 'return c->error=SE_TARGET; /* x87 environment save/restore not modeled */'
    ops = ins.operands
    mem = ops[0] if ops and ops[0].type == x86.X86_OP_MEM else None
    addr = fn.addr(ins, mem) if mem is not None else None
    size = mem.size if mem is not None else 0
    regs = _regs(ins.op_str)
    if n == 'fld':
        if mem is not None:
            return f'if(se_x87_fld(c,{addr},{size}))return c->error;'
        return f'if(se_x87_fld_r(c,{regs[-1] if regs else 1}))return c->error;'
    if n in ('fst', 'fstp'):
        pop = int(n == 'fstp')
        if mem is not None:
            return f'if(se_x87_fst(c,{addr},{size},{pop}))return c->error;'
        return f'if(se_x87_fst_r(c,{regs[-1] if regs else 1},{pop}))return c->error;'
    if n in ('fcom', 'fcomp'):
        pop = int(n == 'fcomp')
        if mem is not None:
            return f'if(se_x87_fcom(c,{addr},{size},{pop}))return c->error;'
        return f'if(se_x87_fcom_r(c,{regs[-1] if regs else 1},{pop}))return c->error;'
    if n in ('fcomi', 'fcompi'):
        return f'if(se_x87_fcomi(c,{regs[-1] if regs else 1},{int(n == "fcompi")}))return c->error;'
    if n in CMOV:
        return f'if(se_x87_fcmov(c,{CMOV[n]},{regs[-1] if regs else 1}))return c->error;'
    if n in ('ficom', 'ficomp'):
        return f'if(se_x87_ficom(c,{addr},{size},{int(n == "ficomp")}))return c->error;'
    if n == 'fild':
        return f'if(se_x87_fild(c,{addr},{size}))return c->error;'
    if n in ('fist', 'fistp', 'fisttp'):
        return f'if(se_x87_fist(c,{addr},{size},{int(n != "fist")},{int(n == "fisttp")}))return c->error;'
    if n == 'fbstp':
        return f'if(se_x87_fbstp(c,{addr},1))return c->error;'
    if n == 'frndint':
        return 'if(se_x87_frndint(c))return c->error;'
    if n == 'f2xm1':
        return 'if(se_x87_f2xm1(c))return c->error;'
    if n == 'ffree':
        return f'if(se_x87_ffree(c,{regs[-1] if regs else 1},0))return c->error;'
    if n == 'ffreep':
        return f'if(se_x87_ffree(c,{regs[-1] if regs else 1},1))return c->error;'
    if n == 'fnstsw':
        return (f'if(se_x87_fnstsw(c,{addr},0))return c->error;' if mem is not None
                else 'if(se_x87_fnstsw(c,0,1))return c->error;')
    m = re.fullmatch(r'fi(add|sub|subr|mul|div|divr)', n)
    if m:
        return f'if(se_x87_fiop(c,{OPS[m.group(1)]},{addr},{size}))return c->error;'
    m = re.fullmatch(r'f(add|sub|subr|mul|div|divr)p?', n)
    if m:
        op, pop = OPS[m.group(1)], int(n.endswith('p'))
        if mem is not None:
            if pop:
                return None  # no memory form for the pop variants
            return f'if(se_x87_farith(c,{op},{addr},{size}))return c->error;'
        # D8-class single-source forms ('fdivr st(2)') act on st(0); DC-class two-operand
        # forms ('fdiv st(2), st(0)') arrive as two st indices in Intel order; DE-class pop
        # forms default to st(1) when capstone prints only one or no operand.
        if len(regs) == 2:
            dst, src = regs
        elif pop:
            dst, src = (regs[0] if regs else 1), 0
        else:
            dst, src = 0, (regs[0] if regs else 1)
        return f'if(se_x87_farith_r(c,{op},{dst},{src},{pop}))return c->error;'
    return None
