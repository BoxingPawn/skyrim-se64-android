"""round21:se64-glm-simdint SSE2 integer SIMD, cache hints, extra LOCK widths, REP byte forms.

Only forms the base lifter rejects are claimed (proved by simdint_cases.py, which
lifts every form with lift.EXTENSIONS emptied and asserts Unsupported); anything
else returns None so the base lifter stays authoritative.
"""
from capstone import x86

_MARK = '/*round21:se64-glm-simdint*/'
# mnemonic -> (lane bytes, lane count, operator) for wraparound lane arithmetic.
_BINARY = {'paddb': (1, 16, '+'), 'psubb': (1, 16, '-'),
           'paddd': (4, 4, '+'), 'psubd': (4, 4, '-'),
           'paddq': (8, 2, '+')}


def _unsupported(message):
    from lift import Unsupported
    raise Unsupported(message)


def _aligned(fn, ins, operand):
    """Legacy SSE m128 operands of non-"u" instructions need 16-byte alignment."""
    if operand.type == x86.X86_OP_MEM and operand.size == 16:
        return f'if(({fn.addr(ins, operand)})&15)return c->error=SE_ALIGNMENT;'
    return ''


def _src_read(fn, ins, temp):
    operand = ins.operands[1]
    size = 16 if operand.type == x86.X86_OP_REG else operand.size
    return fn.vector_read(ins, operand, temp, size)


def statement(fn, ins):
    n, ops = ins.mnemonic, ins.operands
    if n in _BINARY and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst or not (fn.xmm(ins, ops[1]) or ops[1].type == x86.X86_OP_MEM):
            return None
        lane, count, op = _BINARY[n]
        return (_MARK + _aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb')
                + f'for(unsigned j=0;j<{count};++j)se_setlane(va,j,{lane},se_lane(va,j,{lane}){op}se_lane(vb,j,{lane}));'
                + f'memcpy({dst},va,16);')
    if n == 'pmulld' and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        return (_MARK + _aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb')
                + 'for(unsigned j=0;j<4;++j){a=se_lane(va,j,4);b=se_lane(vb,j,4);'
                  'se_setlane(va,j,4,(uint32_t)((uint64_t)((int64_t)(int32_t)(uint32_t)a*(int64_t)(int32_t)(uint32_t)b)));}'
                + f'memcpy({dst},va,16);')
    if n == 'packuswb' and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        return (_MARK + _aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb')
                + f'for(unsigned j=0;j<16;++j){{int32_t s=(int16_t)se_lane(j<8?va:vb,j&7,2);'
                  f'{dst}[j]=(uint8_t)(s<0?0:(s>255?255:s));}}')
    if n in ('punpcklbw', 'punpcklwd', 'punpckldq') and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        size = {'punpcklbw': 1, 'punpcklwd': 2, 'punpckldq': 4}[n]
        body = ''.join(f'memcpy({dst}+{j * 2 * size},va+{j * size},{size});memcpy({dst}+{j * 2 * size + size},vb+{j * size},{size});'
                       for j in range(8 // size))
        return _MARK + _aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb') + body
    if n in ('pshuflw', 'pshufhw') and len(ops) == 3 and ops[2].type == x86.X86_OP_IMM:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        control = ops[2].imm & 255
        # PSHUFLW/PSHUFHW copy the unshuffled half from the SOURCE operand.
        if n == 'pshuflw':
            body = ''.join(f'memcpy({dst}+{j * 2},vb+{((control >> (2 * j)) & 3) * 2},2);' for j in range(4))
            body += f'memcpy({dst}+8,vb+8,8);'
        else:
            body = f'memcpy({dst},vb,8);'
            body += ''.join(f'memcpy({dst}+{j * 2},vb+{8 + ((control >> (2 * (j - 4))) & 3) * 2},2);' for j in range(4, 8))
        return _MARK + _aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb') + body
    if n in ('psrad', 'psrld') and len(ops) == 2 and ops[1].type == x86.X86_OP_IMM:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        count = ops[1].imm & 255
        if n == 'psrld':
            if count > 31:
                return _MARK + f'memset({dst},0,16);'
            return _MARK + f'for(unsigned j=0;j<4;++j)se_setlane({dst},j,4,((uint32_t)se_lane({dst},j,4))>>{count});'
        if count > 31:  # every lane becomes its sign bits
            return (_MARK + f'for(unsigned j=0;j<4;++j){{uint32_t x=(uint32_t)se_lane({dst},j,4);'
                    f'se_setlane({dst},j,4,(x&UINT32_C(0x80000000))?UINT32_MAX:0);}}')
        if not count:
            return _MARK + ';'
        return _MARK + f'for(unsigned j=0;j<4;++j)se_setlane({dst},j,4,(uint32_t)((int32_t)(uint32_t)se_lane({dst},j,4)>>{count}));'
    if n == 'psrad' and len(ops) == 2 and fn.xmm(ins, ops[1]):
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        # Variable count taken from the source's low 64 bits; >=32 saturates to the sign.
        return (_MARK + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb')
                + 'a=se_lane(vb,0,8);for(unsigned j=0;j<4;++j){uint32_t x=(uint32_t)se_lane(va,j,4),r;'
                  'r=(x&UINT32_C(0x80000000))?UINT32_MAX:0;if(a<32)r=(uint32_t)((int32_t)x>>(unsigned)a);'
                  'se_setlane(va,j,4,r);}'
                + f'memcpy({dst},va,16);')
    if n == 'pmovzxbd' and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        return (_MARK + _src_read(fn, ins, 'va')
                + f'for(unsigned j=0;j<4;++j)se_setlane({dst},j,4,va[j]);')
    if n == 'movntps' and len(ops) == 2:
        src = fn.xmm(ins, ops[1])
        if src and ops[0].type == x86.X86_OP_MEM and ops[0].size == 16:
            return (_MARK + f'if(({fn.addr(ins, ops[0])})&15)return c->error=SE_ALIGNMENT;'
                    f'memcpy(va,{src},16);se_vstore(c,{fn.addr(ins, ops[0])},va,16);if(c->error)return c->error;')
        return None
    if n == 'prefetchnta' and len(ops) == 1 and ops[0].type == x86.X86_OP_MEM:
        # Architectural nonfaulting cache hint: no guest access, no state change.
        return _MARK + ';'
    if 0xf0 in ins.prefix and n.removeprefix('lock ') in ('xadd', 'inc', 'dec') and ops and ops[0].type == x86.X86_OP_MEM:
        name = n.removeprefix('lock ')
        bits = ops[0].size * 8
        if bits not in (8, 16, 64):
            return None  # 32-bit LOCK forms stay with the verified base lifter
        ctype = {8: 'uint8_t', 16: 'uint16_t', 64: 'uint64_t'}[bits]
        size = ops[0].size
        addr = fn.addr(ins, ops[0])
        head = (f'{{uint8_t*p=se_ptr(c,{addr},{size},1);if(!p)return c->error;'
                f'if(({addr}&{size - 1})||((uintptr_t)p&{size - 1}))return c->error=SE_ALIGNMENT;')
        if name == 'xadd':
            if len(ops) != 2 or ops[1].type != x86.X86_OP_REG or ops[1].size != size:
                _unsupported('LOCK XADD operand shape')
            # Turn-serialized guest: one plain RMW is atomic w.r.t. other guest
            # threads; flags are exactly the unlocked ADD flags.
            return (_MARK + f'b={fn.value(ins, ops[1])};' + head
                    + f'{ctype} old=__atomic_fetch_add(({ctype}*)(void*)p,({ctype})b,__ATOMIC_SEQ_CST);a=old;'
                    + f'(void)se_add(c,a,b,{bits});' + fn.put(ins, ops[1], 'a') + '}')
        if len(ops) != 1:
            _unsupported(f'LOCK {name.upper()} operand shape')
        fetch = 'sub' if name == 'dec' else 'add'
        return (_MARK + head
                + f'{ctype} old=__atomic_fetch_{fetch}(({ctype}*)(void*)p,({ctype})1,__ATOMIC_SEQ_CST);a=old;'
                + f'(void)se_incdec(c,a,{bits},{int(name == "dec")});' + '}')
    if n in ('rep stosb', 'rep movsb') and ins.addr_size == 8 and bytes(ins.bytes) in (b'\xf3\xaa', b'\xf3\xa4'):
        # DF=1 stays an explicit stop (no state change before it); DF=0 walks bytes
        # with the completed-iteration commit policy of se_rep_stos32.
        head = 'if(c->flags&UINT64_C(0x400))return c->error=SE_TRAP;'
        if n == 'rep stosb':
            return (_MARK + head + 'while(c->r[1]){se_store(c,c->r[7],(uint8_t)c->r[0],1);if(c->error)return c->error;'
                    '--c->r[1];c->r[7]+=1;if(++c->steps>c->step_limit)return c->error=SE_STEPS;}')
        return (_MARK + head + 'while(c->r[1]){t=se_load(c,c->r[6],1);if(c->error)return c->error;'
                'se_store(c,c->r[7],(uint8_t)t,1);if(c->error)return c->error;'
                '--c->r[1];c->r[6]+=1;c->r[7]+=1;if(++c->steps>c->step_limit)return c->error=SE_STEPS;}')
    return None
