#!/usr/bin/env python3
"""Independent x64 unwind reference (se64-glm-rtlunwind).

Written from the Microsoft x64 unwind-data documentation (UWOP_* semantics,
prologue-offset partial application, UNW_FLAG_CHAININFO chaining, handler
placement) WITHOUT reference to seh64.h.  Used to differentially test the
routed se_seh_virtual_unwind_import64 / se_unwind_codes64 against the real
original SkyrimSE.exe .pdata (read-only).
"""
import struct, sys

UWOP = {0: 'PUSH_NONVOL', 1: 'ALLOC_LARGE', 2: 'ALLOC_SMALL', 3: 'SET_FPREG',
        4: 'SAVE_NONVOL', 5: 'SAVE_NONVOL_FAR', 6: 'SPARE_CODE1', 7: 'SPARE_CODE2',
        8: 'SAVE_XMM128', 9: 'SAVE_XMM128_FAR', 10: 'PUSH_MACHFRAME'}


class Image:
    def __init__(self, path):
        d = open(path, 'rb').read()
        assert d[:2] == b'MZ'
        pe = struct.unpack_from('<I', d, 0x3c)[0]
        assert d[pe:pe+4] == b'PE\0\0'
        self.nsec = struct.unpack_from('<H', d, pe + 6)[0]
        opth = struct.unpack_from('<H', d, pe + 20)[0]
        magic = struct.unpack_from('<H', d, pe + 24)[0]
        assert magic == 0x20b
        self.base = struct.unpack_from('<Q', d, pe + 24 + 24)[0]
        exc = struct.unpack_from('<II', d, pe + 24 + 112 + 3*8)
        self.pdata_rva, self.pdata_size = exc
        self.sections = []
        sec = pe + 24 + opth
        for i in range(self.nsec):
            vsz, va, szr, pr = struct.unpack_from('<IIII', d, sec + 40*i + 8)
            self.sections.append((va, vsz, pr, szr))
        self.d = d

    def rva2off(self, rva):
        for va, vsz, pr, szr in self.sections:
            if va <= rva < va + max(vsz, szr) and va:
                off = pr + (rva - va)
                if off < len(self.d):
                    return off
        return None

    def u8(self, rva): return self.d[self.rva2off(rva)]
    def u16(self, rva): return struct.unpack_from('<H', self.d, self.rva2off(rva))[0]
    def u32(self, rva): return struct.unpack_from('<I', self.d, self.rva2off(rva))[0]
    def raw(self, rva, n):
        o = self.rva2off(rva); return self.d[o:o+n]


class UnwindInfo:
    __slots__ = ('rva', 'ver', 'flags', 'prolog', 'count', 'framereg', 'frameoff',
                 'codes', 'handler', 'handler_data', 'chain')

    def ops(self):
        out = []
        for i in range(self.count):
            op = self.codes[i]
            kind, info, at = (op >> 12) & 15, op >> 12, op & 255
            out.append(((op >> 8) & 15, op >> 12, op & 255))
        return out


def read_uinfo(img, rva):
    u = UnwindInfo()
    u.rva = rva
    b0 = img.u8(rva); b1 = img.u8(rva + 1); b2 = img.u8(rva + 2); b3 = img.u8(rva + 3)
    u.ver, u.flags, u.prolog, u.count = b0 & 7, b0 >> 3, b1, b2
    u.framereg, u.frameoff = b3 & 15, b3 >> 4
    u.codes = struct.unpack_from('<%dH' % u.count, img.d, img.rva2off(rva + 4))
    u.handler = u.handler_data = u.chain = None
    if u.flags & 7:  # any of E/U/CHAIN has a payload after the codes
        off = rva + 4 + 2 * u.count
        off = (off + 3) & ~3
        if u.flags & 4:  # CHAININFO: RUNTIME_FUNCTION follows
            u.chain = img.u32(off), img.u32(off + 4), img.u32(off + 8)
        else:
            u.handler = img.u32(off)
            u.handler_data = off + 4
    return u


def decode_ops(img, u):
    """Decode to a flat list of (uword_op, extra_words, semantic dict)."""
    out = []
    slots = 0
    while slots < u.count:
        op = u.codes[slots]
        kind, info, at = (op >> 8) & 15, op >> 12, op & 255
        if kind == 1:  # ALLOC_LARGE
            if info == 0:
                out.append((kind, info, at, u.codes[slots+1] * 8)); slots += 2
            elif info == 1:
                w = u.codes[slots+1] | (u.codes[slots+2] << 16)
                out.append((kind, info, at, w)); slots += 3
            else:
                raise ValueError('ALLOC_LARGE info=2')
        elif kind in (4, 8):
            out.append((kind, info, at, u.codes[slots+1] * (8 if kind == 4 else 16))); slots += 2
        elif kind in (5, 9):
            # FAR forms carry a full 32-bit BYTE offset (not slot-scaled)
            w = u.codes[slots+1] | (u.codes[slots+2] << 16)
            out.append((kind, info, at, w)); slots += 3
        elif kind == 0:
            out.append((kind, info, at, None)); slots += 1
        elif kind == 2:
            out.append((kind, info, at, None)); slots += 1
        elif kind == 3:
            out.append((kind, info, at, None)); slots += 1
        elif kind == 10:
            out.append((kind, info, at, None)); slots += 1
        else:
            raise ValueError('reserved op %d' % kind)
    return out


class Mem:
    """Guest stack image addressed by absolute guest address."""

    def __init__(self, base, size):
        self.base = base
        self.b = bytearray(size)

    def __getitem__(self, sl):
        if isinstance(sl, int):
            return self.b[sl - self.base]
        return self.b[sl.start - self.base:sl.stop - self.base]

    def __setitem__(self, sl, v):
        if isinstance(sl, int):
            self.b[sl - self.base] = v
            return
        self.b[sl.start - self.base:sl.stop - self.base] = v

    def fill(self, f):
        for off in range(0, len(self.b), 8):
            self.b[off:off+8] = f(off).to_bytes(8, 'little')


class RefUnwinder:
    """Documented-semantics virtual unwind. mem: Mem addressed absolutely.
    regs: list of 16 ints, xmm: 16 lists of 16 bytes, rsp, rip."""

    def __init__(self, img):
        self.img = img

    def rd64(self, mem, a):
        return int.from_bytes(mem[a:a+8], 'little')

    def unwind_codes(self, u, off_in_func, regs, xmm, rsp, rip, mem, framebase):
        """Apply ONE unwind info's codes. off_in_func: control pc - function begin."""
        in_prolog = off_in_func < u.prolog
        ops = decode_ops(self.img, u)
        mach = False
        for kind, info, at, arg in ops:
            if in_prolog and at > off_in_func:
                continue  # instruction not yet executed
            if kind == 0:  # PUSH_NONVOL
                regs[info] = self.rd64(mem, rsp); rsp += 8
            elif kind == 1 or kind == 2:
                q = arg if kind == 1 else info * 8 + 8
                rsp += q
            elif kind == 3:  # SET_FPREG
                r = u.framereg
                rsp = regs[r] - u.frameoff * 16
            elif kind in (4, 5):  # SAVE_NONVOL(_FAR)
                regs[info] = self.rd64(mem, framebase + arg)
            elif kind in (8, 9):
                xmm[info] = bytes(mem[framebase+arg:framebase+arg+16])
            elif kind == 10:  # PUSH_MACHFRAME
                q = 8 if info else 0
                rip = self.rd64(mem, rsp + q)
                rsp = self.rd64(mem, rsp + q + 24)
                mach = True
        return rsp, rip, mach

    def epilogue(self, control, entry, u, regs, xmm, rsp, mem):
        # Independent recognition uses Capstone instruction/operand decoding,
        # rather than the C runtime's byte recognizer.
        import capstone
        from capstone.x86 import X86_OP_REG, X86_OP_IMM, X86_OP_MEM
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True
        begin, end, _ = entry
        try:
            code = self.img.raw(control, min(256, end-control))
        except Exception:
            return None
        insns = list(md.disasm(code, self.img.base+control))
        regnames = ['rax','rcx','rdx','rbx','rsp','rbp','rsi','rdi'] + ['r%d'%i for i in range(8,16)]
        nv = {3,5,6,7,12,13,14,15}; pos = 0; rr = list(regs)
        if not insns: return None
        ins = insns[0]
        if ins.mnemonic == 'add' and ins.op_str.startswith('rsp,'):
            if ins.operands[1].type != X86_OP_IMM or ins.operands[1].imm < 0: return None
            rsp += ins.operands[1].imm; pos += 1
        elif ins.mnemonic == 'lea' and ins.op_str.startswith('rsp,'):
            op = ins.operands[1]
            if op.type != X86_OP_MEM or op.mem.index or not op.mem.base: return None
            name = ins.reg_name(op.mem.base)
            if not u.framereg or name != regnames[u.framereg]: return None
            rsp = rr[u.framereg] + op.mem.disp; pos += 1
        while pos < len(insns) and insns[pos].mnemonic == 'pop':
            ins = insns[pos]
            if len(ins.operands)!=1 or ins.operands[0].type != X86_OP_REG: return None
            name = ins.reg_name(ins.operands[0].reg)
            if name not in regnames or regnames.index(name) not in nv: return None
            k=regnames.index(name); rr[k]=self.rd64(mem,rsp);rsp+=8;pos+=1
        if pos>=len(insns): return None
        ins=insns[pos]; extra=0
        if ins.mnemonic in ('ret','repz ret','rep ret'):
            extra = ins.operands[0].imm if ins.operands else 0
        elif ins.mnemonic == 'jmp':
            op=ins.operands[0]
            if op.type==X86_OP_IMM:
                if self.img.base+begin<=op.imm<self.img.base+end: return None
            elif op.type==X86_OP_MEM:
                # ABI allows memory tail jumps only with ModRM.mod == 00.
                if ins.bytes[0]!=0xff or ins.bytes[1]>>6: return None
            elif op.type==X86_OP_REG:
                if ins.bytes[0]&0xf8 != 0x48: return None
            else: return None
        else: return None
        rip=self.rd64(mem,rsp);rsp+=8+extra;regs[:]=rr
        return rsp,rip

    def virtual_unwind(self, control, entry, regs, xmm, rsp, rip, mem):
        begin, end, urva = entry
        if not begin<=control<end: return None
        u = read_uinfo(self.img, urva)
        off=control-begin; active=(off>=u.prolog)
        fp_set=active or any(k==3 and at<=off for k,info,at,arg in decode_ops(self.img,u))
        est=regs[u.framereg]-16*u.frameoff if u.framereg and fp_set else rsp
        if active:
            epi=self.epilogue(control,entry,u,regs,xmm,rsp,mem)
            if epi is not None:
                nrsp,nrip=epi
                return est,nrsp,nrip,None,None,0,'ok'
        handler=handler_data=None;chain_len=0
        while True:
            rsp,rip,mach=self.unwind_codes(u,off if not chain_len else 1<<40,regs,xmm,rsp,rip,mem,est)
            if active and u.flags&3:
                handler=u.handler;handler_data=((u.rva+4+2*u.count+3)&~3)+4
            if not u.flags&4: break
            chain_len+=1
            if chain_len>32: return None
            begin,end,urva=u.chain;u=read_uinfo(self.img,urva)
        if not mach:
            rip=self.rd64(mem,rsp);rsp+=8
        return est,rsp,rip,handler,handler_data,chain_len,'ok'


def load_pdata(img):
    n = img.pdata_size // 12
    entries = []
    for i in range(n):
        b, e, u = img.u32(img.pdata_rva + 12*i), img.u32(img.pdata_rva + 12*i + 4), img.u32(img.pdata_rva + 12*i + 8)
        entries.append((b, e, u))
    return entries
