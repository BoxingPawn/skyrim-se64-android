"""Root 2026-11-02: forms in the bundle-round-3 lift census (225,842 targets) that the base
lifter rejected: PEXTRW r32,xmm,imm; PCMPEQB/W/D; PADDW/PSUBW; PACKSSDW; CMC; SAHF; LAHF;
LEAVE (64-bit). Register and m128 forms; verified by insn_oracle64.py against native x86
(register forms) and check_misc3_64.c (LEAVE, memory forms)."""
from capstone import x86

_LANES = {'pcmpeqb': 1, 'pcmpeqw': 2, 'pcmpeqd': 4, 'paddw': 2, 'psubw': 2}
_FLAGS5 = '(uint64_t)(SF|ZF|AF|PF|CF)'


def _aligned(fn, ins, operand):
    if operand.type == x86.X86_OP_MEM and operand.size == 16:
        return f'if(({fn.addr(ins, operand)})&15)return c->error=SE_ALIGNMENT;'
    return ''


def statement(fn, ins):
    n, ops = ins.mnemonic, ins.operands
    if n in _LANES and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst or not (fn.xmm(ins, ops[1]) or ops[1].type == x86.X86_OP_MEM):
            return None
        lane = _LANES[n]; count = 16 // lane; mask = (1 << (lane * 8)) - 1
        if n.startswith('pcmpeq'):
            expr = f'se_lane(va,j,{lane})==se_lane(vb,j,{lane})?UINT64_C({mask:#x}):0'
        else:
            expr = f'(se_lane(va,j,{lane}){"+" if n == "paddw" else "-"}se_lane(vb,j,{lane}))&UINT64_C({mask:#x})'
        return (_aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + fn.vector_read(ins, ops[1], 'vb', 16)
                + f'for(unsigned j=0;j<{count};++j)se_setlane(va,j,{lane},{expr});memcpy({dst},va,16);')
    if n == 'packssdw' and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst or not (fn.xmm(ins, ops[1]) or ops[1].type == x86.X86_OP_MEM):
            return None
        return (_aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + fn.vector_read(ins, ops[1], 'vb', 16)
                + 'for(unsigned j=0;j<8;++j){int64_t s=(int32_t)(uint32_t)se_lane(j<4?va:vb,j&3,4);'
                  f'se_setlane({dst},j,2,(uint16_t)(int16_t)(s<-32768?-32768:(s>32767?32767:s)));}}')
    if n == 'pextrw' and len(ops) == 3 and ops[0].type == x86.X86_OP_REG and ops[2].type == x86.X86_OP_IMM:
        src = fn.xmm(ins, ops[1])
        if not src or ops[0].size not in (4, 8):
            return None
        return fn.put(ins, ops[0], f'se_lane({src},{ops[2].imm & 7},2)')
    if n == 'cmc' and not ops:
        return 'c->flags^=(uint64_t)CF;'
    if n == 'sahf' and not ops:
        return (f'c->flags=(c->flags&~{_FLAGS5})|((c->r[0]>>8)&{_FLAGS5});'
                f'c->defined_flags|={_FLAGS5};')
    if n == 'lahf' and not ops:
        # AH = SF:ZF:0:AF:0:PF:1:CF; undefined source flags stay as stored bits.
        return f'c->r[0]=(c->r[0]&~UINT64_C(0xff00))|((((c->flags&{_FLAGS5})|2)&0xff)<<8);'
    if n == 'leave' and not ops and ins.addr_size == 8:
        # RSP=RBP; RBP=POP. The load happens before any register changes.
        return 't=se_load(c,c->r[5],8);if(c->error)return c->error;c->r[4]=c->r[5]+8;c->r[5]=t;'
    return None
