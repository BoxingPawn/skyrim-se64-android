"""Root 2026-11-01: forms left untranslated by the static census over 18188 requested bodies.
RDTSC, PSLLQ xmm,imm / PSRLQ xmm,imm, PSLLD/PSLLQ/PSRLQ xmm,xmm (count in low qword),
CVTTPD2DQ xmm,xmm|m128, PINSRW xmm,r32,imm, BTC r32/r64,imm|reg. Verified by insn_oracle64.py
against native x86 (register forms) and check_cvttpd2dq64 cases there."""
from capstone import x86

HEADERS = {'misc2_64.h': ('se_rdtsc64(', 'se_cvttpd2dq64(')}


def statement(fn, ins):
    n, ops = ins.mnemonic, ins.operands
    if n == 'rdtsc' and not ops:
        return 'if(se_rdtsc64(c))return c->error;'
    if n in ('psllq', 'psrlq', 'pslld') and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        lanes, width = (2, 8) if n != 'pslld' else (4, 4)
        bits = width * 8
        op = '<<' if n.startswith('psll') else '>>'
        mask = 'UINT64_MAX' if width == 8 else 'UINT64_C(0xffffffff)'
        if ops[1].type == x86.X86_OP_IMM:
            if n == 'pslld':
                return None  # base lifter owns PSLLD imm
            count = ops[1].imm & 255
            if count >= bits:
                return f'memset({dst},0,16);'
            return f'for(unsigned j=0;j<{lanes};++j)se_setlane({dst},j,{width},(se_lane({dst},j,{width}){op}{count})&{mask});'
        src = fn.xmm(ins, ops[1])
        if not src:
            return None
        return (f'a=se_lane({src},0,8);if(a>={bits})memset({dst},0,16);else '
                f'for(unsigned j=0;j<{lanes};++j)se_setlane({dst},j,{width},(se_lane({dst},j,{width}){op}a)&{mask});')
    if n == 'cvttpd2dq' and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        align = f'if(({fn.addr(ins, ops[1])})&15)return c->error=SE_ALIGNMENT;' if ops[1].type == x86.X86_OP_MEM else ''
        return align + fn.vector_read(ins, ops[1], 'vb', 16) + f'if(se_cvttpd2dq64(c,{dst},vb))return c->error;'
    if n == 'pinsrw' and len(ops) == 3 and ops[1].type == x86.X86_OP_REG and ops[2].type == x86.X86_OP_IMM:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        return f'se_setlane({dst},{ops[2].imm & 7},2,(uint16_t){fn.value(ins, ops[1])});'
    if n == 'btc' and len(ops) == 2 and ops[0].type == x86.X86_OP_REG and ops[0].size in (4, 8) and \
            (ops[1].type == x86.X86_OP_IMM or (ops[1].type == x86.X86_OP_REG and ops[1].size == ops[0].size)):
        bits = ops[0].size * 8
        return (f'a={fn.value(ins, ops[0])};b={fn.value(ins, ops[1])}&{bits - 1};'
                'c->flags=(c->flags&~(uint64_t)CF)|((a>>b)&1);'
                'c->defined_flags=(c->defined_flags&~(uint64_t)(OF|SF|AF|PF))|CF;'
                + fn.put(ins, ops[0], 'a^(UINT64_C(1)<<b)'))
    return None
