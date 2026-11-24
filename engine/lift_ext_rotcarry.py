"""RCL/RCR (all count forms, CF chain, OF only for count==1) and STD/CLD (DF).

Census of the original .text: rcl 35 occurrences (10 forms), rcr 14 (5 forms),
std 75, cld 75 - the largest non-x87 gap left by the sweep (std/cld/rcl/rcr were
explicit stops in se64-glm-oraclesweep's untranslated_forms.tsv). stc/clc (61/43),
cmc (43), sahf/lahf (62/40) were already lifted by lift_ext_liftops/_misc3.

rotate_carry64.h: the (bits+1)-bit rotate-through-carry cycle, count masked like
every x86 rotate, CF defined for any non-zero count, OF only for count==1,
count==0 changes nothing. flags_df64.h: DF only; the lifted string ops already
honor DF for their pointer direction.

Only forms the base lifter rejects are claimed. Native-x86 verification:
check_rotcarry64.c plus the fixed memory-form oracle (oracle_mem64.py)."""
from capstone import x86
from lift import Unsupported

HEADERS = {'rotate_carry64.h': ('se_rclrcr(',), 'flags_df64.h': ('se_df64(')}


def statement(fn, ins):
    n, ops = ins.mnemonic, ins.operands
    if n in ('rcl', 'rcr') and len(ops) == 2 and ops[0].size in (1, 2, 4, 8):
        count = ops[1]
        reg = ins.reg_name(count.reg) if count.type == x86.X86_OP_REG else ''
        if not (count.type == x86.X86_OP_IMM or (count.type == x86.X86_OP_REG and reg == 'cl')):
            raise Unsupported('rcl/rcr count operand')
        bits = ops[0].size * 8
        # Read both operands before any write: a memory RMW keeps its fault order.
        return (f't={fn.value(ins, ops[0])};b={fn.value(ins, ops[1])};if(c->error)return c->error;'
                f'{{uint64_t r;if(se_rclrcr(c,t,b,{bits},{int(n == "rcr")},&r))return c->error;'
                f'{fn.put(ins, ops[0], "r")}}}')
    if n in ('std', 'cld') and not ops:
        return f'if(se_df64(c,{int(n == "std")}))return c->error;'
    return None
