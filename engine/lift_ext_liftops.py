"""se64-glm-liftops 2026-11-02: real-code forms the bundle-round-5 lift rejected
(lift-me5.log, 96 unsupported_instruction sites; census in the agent workspace):

  LOCK OR r/m32,imm8      0x140001056/0x14000109c  CRT startup full barrier
  BT r/m32,imm8 (memory)  0x14153b367/0x14153b3c7/0x14153b6da  UCRT __isa_available gates
  INT 0x29 / INT1         0x14153c928 + 3 more (pdata) __fastfail; ICEBP trap
  STMXCSR/LDMXCSR m32     0x140f21058/0x140f21072  (pdata)
  PSHUFB                  0x14153b3f5/0x14153b3fe   (SSSE3)
  PSLLW/PSRLW imm8+count  0x140c98fb0 x8           (pdata)
  PUNPCKHWD/PUNPCKHDQ     0x140c98fb0 x5           (pdata)
  PSUBQ                   0x140e7d460 x4           (pdata)
  PMOVSXDQ                0x140e7db50              (pdata)
  CLC/STC                 0x1403272c0/0x14041e4a8/0x140597d15
  VZEROUPPER              0x14153b3b8/0x14153b70c   XMM-visible state unchanged
  AVX2 VEX (vmovdqu/vpermq/vpshufb ymm)            explicit SE_TARGET stop: SeCpu has
                          no YMM upper halves; the forms only occur behind the
                          CPUID/__isa_available AVX2 gate in the UCRT memmove family.

All other census forms (cli/in/out/int/iretd/retf/enter/loop/lodsb/scasd/stosb/
outsd/fadd/popfq/segment-register moves/lock-rep) are misaligned or data
misdecodes in the original image and stay rejected; see the census TSV.
Only forms the base lifter rejects are claimed: register forms are verified by
insn_oracle64.py against native x86, memory forms/traps by check_liftops_64.py
(native x86 reference for BT/LOCK OR, independent lane models for the rest)."""
from capstone import x86

_MARK = '/*se64-glm-liftops*/'


def _unsupported(message):
    from lift import Unsupported
    raise Unsupported(message)


def _aligned(fn, ins, operand):
    """Legacy SSE m128 operands of non-"u" instructions need 16-byte alignment."""
    if operand.type == x86.X86_OP_MEM and operand.size == 16:
        return f'if(({fn.addr(ins, operand)})&15)return c->error=SE_ALIGNMENT;'
    return ''


def _src_read(fn, ins, temp):
    """m64 sources (PMOVSXDQ) read 8 bytes; register sources copy 16."""
    operand = ins.operands[1]
    size = 16 if operand.type == x86.X86_OP_REG else operand.size
    return fn.vector_read(ins, operand, temp, size)


def _ymm(ins):
    """True when any operand references 256-bit YMM state (VEX.256 only)."""
    for operand in ins.operands:
        if operand.type == x86.X86_OP_REG and ins.reg_name(operand.reg).startswith('ymm'):
            return True
        if operand.type == x86.X86_OP_MEM and operand.size == 32:
            return True
    return False


def statement(fn, ins):
    n, ops = ins.mnemonic, ins.operands
    # --- traps: __fastfail (never continuable) and ICEBP/#DB ---
    if n == 'int' and len(ops) == 1 and ops[0].type == x86.X86_OP_IMM and ops[0].imm == 0x29:
        # INT 0x29 raises a fail-fast exception the guest cannot continue from.
        return _MARK + 'return c->error=SE_TRAP;'
    if n == 'int1' and not ops:
        return _MARK + 'return c->error=SE_TRAP;'
    if n in ('clc', 'stc') and not ops:
        edit = 'c->flags&=~(uint64_t)CF;' if n == 'clc' else 'c->flags|=(uint64_t)CF;'
        return _MARK + edit + 'c->defined_flags|=(uint64_t)CF;'
    # --- AVX2 VEX.256: no YMM state in SeCpu, so an explicit stop, never fake success.
    if _ymm(ins) and n in ('vmovdqu', 'vpermq', 'vpshufb', 'vmovdqa', 'vpaddd', 'vpsubd'):
        return _MARK + 'return c->error=SE_TARGET; /* VEX.256: no YMM state in SeCpu */'
    if n == 'vzeroupper' and not ops:
        # Zeroes the upper halves of YMM0-15, which SeCpu does not model: every
        # other 256-bit VEX form stops explicitly, so no observable state changes.
        return _MARK + ';'
    # --- LOCK OR r/m,imm8: atomic read-modify-write, OR flags, value result ---
    if 0xf0 in ins.prefix and n == 'lock or' and len(ops) == 2 and ops[0].type == x86.X86_OP_MEM \
            and ops[0].size in (1, 2, 4, 8) and ops[1].type == x86.X86_OP_IMM:
        size, bits = ops[0].size, ops[0].size * 8
        ctype = {1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t', 8: 'uint64_t'}[size]
        imm = fn.value(ins, ops[1])
        return (_MARK + f'b={imm};{{uint8_t*p=se_ptr(c,{fn.addr(ins, ops[0])},{size},1);if(!p)return c->error;'
                f'if(({fn.addr(ins, ops[0])}&{size - 1})||((uintptr_t)p&{size - 1}))return c->error=SE_ALIGNMENT;'
                f'uint64_t old=__atomic_fetch_or(({ctype}*)(void*)p,({ctype})b,__ATOMIC_SEQ_CST);'
                f'(void)se_logic(c,old|b,{bits});}}')
    # --- BT r/m,imm8 (memory base): immediate offsets are taken modulo the
    #     operand size (native-probed in check_liftops_64.c), CF only is defined.
    if n == 'bt' and len(ops) == 2 and ops[0].type == x86.X86_OP_MEM and ops[0].size in (2, 4, 8) \
            and ops[1].type == x86.X86_OP_IMM:
        bits = ops[0].size * 8
        return (_MARK + f'a=se_load(c,{fn.addr(ins, ops[0])},{ops[0].size});if(c->error)return c->error;'
                f'b={ops[1].imm & (bits - 1)};'
                'c->flags=(c->flags&~(uint64_t)CF)|((a>>b)&1);'
                'c->defined_flags=(c->defined_flags&~(uint64_t)(OF|SF|AF|PF))|CF;')
    # --- MXCSR store/load: reserved bits set in the source raise #GP (trap, no change).
    if n == 'stmxcsr' and len(ops) == 1 and ops[0].type == x86.X86_OP_MEM and ops[0].size == 4:
        return _MARK + f'se_store(c,{fn.addr(ins, ops[0])},c->mxcsr,4);'
    if n == 'ldmxcsr' and len(ops) == 1 and ops[0].type == x86.X86_OP_MEM and ops[0].size == 4:
        return (_MARK + f'a=se_load(c,{fn.addr(ins, ops[0])},4);if(c->error)return c->error;'
                'if(a&UINT32_C(0xffff0000))return c->error=SE_TRAP;c->mxcsr=(uint32_t)a;')
    # --- SSE integer forms ---
    if n == 'pshufb' and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if dst and (fn.xmm(ins, ops[1]) or ops[1].type == x86.X86_OP_MEM):
            # The table is the ORIGINAL destination, the mask the source.
            return (_MARK + _aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb')
                    + f'for(unsigned j=0;j<16;++j){dst}[j]=(vb[j]&0x80)?0:va[vb[j]&0x0f];')
    if n == 'psubq' and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if dst and (fn.xmm(ins, ops[1]) or ops[1].type == x86.X86_OP_MEM):
            return (_MARK + _aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb')
                    + 'for(unsigned j=0;j<2;++j)se_setlane(va,j,8,se_lane(va,j,8)-se_lane(vb,j,8));'
                    + f'memcpy({dst},va,16);')
    if n == 'pmovsxdq' and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if dst and (fn.xmm(ins, ops[1]) or ops[1].type == x86.X86_OP_MEM):
            # The upper 64 bits of the destination are zeroed.
            return (_MARK + _src_read(fn, ins, 'va') + f'memset({dst},0,16);'
                    + f'for(unsigned j=0;j<2;++j)se_setlane({dst},j,8,se_sext(se_lane(va,j,4),32));')
    if n in ('punpckhwd', 'punpckhdq') and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if dst and (fn.xmm(ins, ops[1]) or ops[1].type == x86.X86_OP_MEM):
            size = 2 if n == 'punpckhwd' else 4
            body = ''.join(f'memcpy({dst}+{j * 2 * size},va+{8 + j * size},{size});'
                           f'memcpy({dst}+{j * 2 * size + size},vb+{8 + j * size},{size});'
                           for j in range(8 // size))
            return _MARK + _aligned(fn, ins, ops[1]) + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb') + body
    if n in ('psllw', 'psrlw') and len(ops) == 2:
        dst = fn.xmm(ins, ops[0])
        if not dst:
            return None
        op = '<<' if n == 'psllw' else '>>'
        if ops[1].type == x86.X86_OP_IMM:
            # Immediate word shift: a count above 15 zeroes every lane.
            count = ops[1].imm & 255
            if count > 15:
                return _MARK + f'memset({dst},0,16);'
            return _MARK + f'for(unsigned j=0;j<8;++j)se_setlane({dst},j,2,se_lane({dst},j,2){op}{count});'
        if fn.xmm(ins, ops[1]):
            # Variable count from the source's low 64 bits; >=16 zeroes every lane.
            return (_MARK + f'memcpy(va,{dst},16);' + _src_read(fn, ins, 'vb')
                    + 'b=se_lane(vb,0,8);if(b>15)memset(va,0,16);'
                    f'else for(unsigned j=0;j<8;++j)se_setlane(va,j,2,se_lane(va,j,2){op}(unsigned)b);'
                    + f'memcpy({dst},va,16);')
    return None
