"""Non-rep string ops at widths 2/4/8, XLATB and LOOP/LOOPE/LOOPNE/JRCXZ.

Exact encodings only (house style of lift_ext_repmovs). The byte string forms
(cmpsb/stosb/lodsb/movsb) are owned by worker se64-vb-liftsweep3 and stay
unclaimed here; x87 stays with the held agent/se64-vb-x87merge branch.
Evidence: aggregate pdata sweep censuses 2026-11-03 (se64-vb-liftsweep1/3/4):
movsd [rdi],[rsi] 0x140003c2c, lodsd 0x140003c34 (sweep1), loop/loope/jrcxz
sites (sweep1/sweep4), xlatb 0x140c0e885/0x140c0e891/0x140c7e1dd (sweep4).
Memory access faults before any register/flag mutation; DF bit 0x400 advances
RSI/RDI; MOVS/LODS/STOS/XLATB leave flags untouched, CMPS writes the six
arithmetic flag bits via se_sub([RSI],[RDI]), LOOP decrements RCX without
touching flags and LOOPE/LOOPNE additionally require ZF/!ZF.
"""

_FORMS = {
    b'\x66\xa5': ('movs', 2), b'\xa5': ('movs', 4), b'\x48\xa5': ('movs', 8),
    b'\x66\xa7': ('cmps', 2), b'\xa7': ('cmps', 4), b'\x48\xa7': ('cmps', 8),
    b'\x66\xab': ('stos', 2), b'\xab': ('stos', 4), b'\x48\xab': ('stos', 8),
    b'\x66\xad': ('lods', 2), b'\xad': ('lods', 4), b'\x48\xad': ('lods', 8),
}
_LOOPS = {b'\xe0': 'loopne', b'\xe1': 'loope', b'\xe2': 'loop', b'\xe3': 'jrcxz'}


def statement(fn, ins):
    raw = bytes(ins.bytes)
    if ins.addr_size != 8:
        return None
    kind = _FORMS.get(raw)
    if kind is not None:
        name, size = kind
        if not ins.mnemonic.startswith(name):
            return None
        step = '(c->flags&UINT64_C(0x400))?(uint64_t)-%d:%d' % (size, size)
        if name == 'movs':
            return ('a=se_load(c,c->r[6],%d);if(c->error)return c->error;'
                    'se_store(c,c->r[7],a,%d);if(c->error)return c->error;'
                    't=%s;c->r[6]+=t;c->r[7]+=t;' % (size, size, step))
        if name == 'cmps':
            return ('a=se_load(c,c->r[6],%d);if(c->error)return c->error;'
                    'b=se_load(c,c->r[7],%d);if(c->error)return c->error;'
                    '(void)se_sub(c,a,b,%d);t=%s;c->r[6]+=t;c->r[7]+=t;'
                    % (size, size, size * 8, step))
        if name == 'lods':
            return ('a=se_load(c,c->r[6],%d);if(c->error)return c->error;'
                    'se_put(c,0,%d,0,a);c->r[6]+=%s;' % (size, size * 8, step))
        # STOS: read AL/AX/EAX/RAX before the store so the fault order is fixed.
        return ('a=se_reg(c,0,%d,0);se_store(c,c->r[7],a,%d);if(c->error)return c->error;'
                'c->r[7]+=%s;' % (size * 8, size, step))
    if raw == b'\xd7' and ins.mnemonic == 'xlatb':
        # XLAT: AL = [RBX + zero_extend(AL)], partial AL write keeps upper RAX.
        return ('a=se_load(c,c->r[3]+se_reg(c,0,8,0),1);if(c->error)return c->error;'
                'se_put(c,0,8,0,a);')
    if len(raw) == 2 and raw[:1] in _LOOPS:
        name = _LOOPS[raw[:1]]
        if ins.mnemonic != name or not ins.operands:
            return None
        target = ins.operands[0].imm
        if name == 'jrcxz':
            condition = 'se_reg(c,1,64,0)==0'
        else:
            condition = 'a!=0'
            if name == 'loope':
                condition += '&&se_cond(c,4)'
            elif name == 'loopne':
                condition += '&&se_cond(c,5)'
        body = ''
        if name != 'jrcxz':
            body = 'a=se_reg(c,1,64,0);a=a-1;se_put(c,1,64,0,a);'
        # LOOP* never enters the CFG walk's tails set (only j* does): an
        # in-body label exists in fn.instructions, everything else is a tail.
        if target in fn.instructions and target not in fn.tails:
            return body + 'if(%s)goto L_%x;' % (condition, target)
        return body + 'if(%s)return se_tail_static(c,UINT64_C(0x%x));' % (condition, target)
    return None
