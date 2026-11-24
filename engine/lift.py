"""Fail-closed AMD64 -> portable C leaf-function translator (initial slice).

Strict mode requires supported decoded CFGs. Prefix tracing may explicitly emit
error stops for unresolved instructions; its original-code oracle must reject
every reached stop. Neither mode has fake-success stubs/interpreter fallback.
"""
from __future__ import annotations
from collections import Counter
from capstone import x86
import re as _re
import importlib.util as _importlib_util
from pathlib import Path as _Path

def _load_extensions():
    """Each tools/se64/lift_ext_*.py defines statement(fn, ins) -> str|None.
    Extensions may claim only forms the base lifter rejects; None defers."""
    result=[]
    for path in sorted(_Path(__file__).with_name('lift.py').parent.glob('lift_ext_*.py')):
        spec=_importlib_util.spec_from_file_location(path.stem,path);module=_importlib_util.module_from_spec(spec);spec.loader.exec_module(module)
        result.append(module.statement)
        EXTENSION_HEADERS.update(getattr(module,'HEADERS',{}))
    return result

# header file -> markers; emitters include a header only where a marker occurs.
EXTENSION_HEADERS={'block_observer64.h': ('se_block_observer_enabled64',),
                   'register_span64.h': ('se_register_span_ready64',),
                   'block_play64.h': ('se_play_enter64',),
                   'block_locals64.h': ('SeLoc',),
                   'play_lean64.h': ('se_play_legacy64',)}


class Unsupported(ValueError):
    pass


REGS = {}
for index, names in enumerate([
    ('rax','eax','ax','al','ah'), ('rcx','ecx','cx','cl','ch'),
    ('rdx','edx','dx','dl','dh'), ('rbx','ebx','bx','bl','bh'),
    ('rsp','esp','sp','spl'), ('rbp','ebp','bp','bpl'),
    ('rsi','esi','si','sil'), ('rdi','edi','di','dil'),
] + [(f'r{i}',f'r{i}d',f'r{i}w',f'r{i}b') for i in range(8,16)]):
    for k, name in enumerate(names):
        REGS[name] = (index, [64,32,16,8,8][k], 8 if k==4 else 0)

CONDS = {name: number for number, names in enumerate([
    ('o',), ('no',), ('b','c','nae'), ('ae','nb','nc'), ('e','z'), ('ne','nz'),
    ('be','na'), ('a','nbe'), ('s',), ('ns',), ('p','pe'), ('np','po'),
    ('l','nge'), ('ge','nl'), ('le','ng'), ('g','nle')]) for name in names}


def constant(v):
    return f'UINT64_C(0x{v & ((1<<64)-1):x})'


# Shared extent-derived limits for AOT bundle generation and JIT callers that
# adopt this helper.  The instruction ceiling bounds code generation; the byte-span
# ceiling is deliberately larger so a real, chain-resolved function is not
# truncated merely because it contains long data-free basic-block paths.
MAX_BODY_INSTRUCTIONS = 131072
MAX_BODY_SPAN = 16 * 1024 * 1024
MAX_UNCHAINED_BODY_SPAN = 65536


def body_limits_for_span(span, chain_bounded=False):
    """Return (instruction budget, byte span) for a bounded function extent.

    Only callers that also pass the resolved extent as Function.end may use
    the larger span ceiling.  The initial JIT/AOT attempt keeps its historical
    64 KiB guard against control flow escaping an incomplete .pdata fragment.
    """
    span = max(0, int(span))
    span_cap = MAX_BODY_SPAN if chain_bounded else MAX_UNCHAINED_BODY_SPAN
    return max(2048, min(MAX_BODY_INSTRUCTIONS, span)), max(16384, min(span_cap, span))


class Function:
    def __init__(self, image, address, end=None, max_instructions=256, max_span=4096, allow_calls=False,
                 allow_indirect_calls=False, allow_tail=False, allow_untranslated=False,
                 local_indirect_targets=None, extra_ranges=None):
        # extra_ranges: additional (lo,hi) decode windows of the SAME function (chained unwind
        # fragments).  Code inside them is decoded with local labels; branches into them are
        # local, branches out of the union stay tails.  None = the historical single window.
        self.extra_ranges = tuple(sorted(extra_ranges)) if extra_ranges else None
        def outside(a):
            if self.extra_ranges:
                for lo,hi in self.extra_ranges:
                    if lo<=a<hi:
                        return False
            return a<address or a>=address+max_span or (end is not None and a>=end)
        self.address, self.instructions, self.calls = address, {}, set()
        self.local_indirect_targets={pc:tuple(sorted(set(values))) for pc,values in (local_indirect_targets or {}).items()}
        for pc,values in self.local_indirect_targets.items():
            if not values or len(values)>256 or any(outside(p) for p in (pc,*values)):
                raise Unsupported('local indirect targets must be bounded inside the function')
        self.tails=set();self.indirect_calls=0
        self.untranslated={}
        self.prefix_stops=set() # explicit oracle boundary before an instruction
        pending = [address]
        occupied = set()
        while pending:
            pc = pending.pop()
            if pc in self.instructions:
                continue
            if outside(pc):
                raise Unsupported(f'external control flow at {pc:#x}, root {address:#x}, span {max_span:#x}')
            if len(self.instructions)>=max_instructions:
                raise Unsupported('instruction budget')
            try:
                ins = image.decode(pc)
            except ValueError as e:
                raise Unsupported('invalid code') from e
            # Instruction intervals are at most 15 bytes.  Track occupied
            # bytes instead of rescanning every decoded instruction at each
            # worklist step (large, valid functions otherwise become O(n^2)).
            if pc in occupied or any(p in self.instructions for p in range(pc + 1, pc + ins.size)):
                raise Unsupported('overlapping instructions')
            self.instructions[pc] = ins
            occupied.update(range(pc, pc + ins.size))
            name = ins.mnemonic.removeprefix('bnd ')if ins.mnemonic in('bnd jae','bnd jne','bnd ret')else ins.mnemonic
            if name == 'ret' or (name == 'repz ret' and bytes(ins.bytes) == b'\xf3\xc3'):
                if ins.operands and not (len(ins.operands)==1 and ins.operands[0].type==x86.X86_OP_IMM and ins.operands[0].imm==0):
                    raise Unsupported('ret immediate')
            elif name in ('int3','ud2'):
                pass # An explicit trap is a terminal error, never fake success.
            elif name == 'jmp' or name.startswith('j') or name in ('loop', 'loope', 'loopne'):
                # LOOP/LOOPE/LOOPNE are conditional branches too (claimed by
                # lift_ext_loopstr): walk target and fallthrough like any jcc.
                if len(ins.operands)!=1 or ins.operands[0].type!=x86.X86_OP_IMM:
                    if name=='jmp' and allow_tail and len(ins.operands)==1:
                        self.indirect_calls+=1
                        pending.extend(self.local_indirect_targets.get(pc,()))
                        continue
                    raise Unsupported('indirect control flow')
                target=ins.operands[0].imm
                if allow_tail and outside(target):
                    self.tails.add(target)
                else:
                    pending.append(target)
                if name!='jmp':
                    pending.append(pc+ins.size)
            elif name=='call' and allow_calls:
                if len(ins.operands)!=1:
                    raise Unsupported('indirect call')
                if ins.operands[0].type==x86.X86_OP_IMM:
                    self.calls.add(ins.operands[0].imm)
                elif allow_indirect_calls:
                    self.indirect_calls+=1
                else:
                    raise Unsupported('indirect call')
                pending.append(pc+ins.size)
            elif name in ('call','int3','ud2','syscall'):
                raise Unsupported(name)
            else:
                pending.append(pc+ins.size)
        # Validate every instruction/operand before returning a usable function.
        for pc in self.local_indirect_targets:
            ins=self.instructions.get(pc)
            if ins is None or ins.mnemonic!='jmp' or len(ins.operands)!=1 or ins.operands[0].type==x86.X86_OP_IMM:
                raise Unsupported('local target declaration is not an indirect jump')
        for ins in self.instructions.values():
            try:self.statement(ins)
            except Unsupported as error:
                if not allow_untranslated:raise
                self.untranslated[ins.address]=str(error)

    @property
    def name(self):
        return f'se_f_{self.address:x}'

    def reg(self, ins, operand):
        name = ins.reg_name(operand.reg)
        if name not in REGS:
            raise Unsupported(f'register {name}')
        return REGS[name]

    def addr(self, ins, operand, effective_only=False):
        mem = operand.mem
        segment = ins.reg_name(mem.segment) if mem.segment else ''
        if segment and segment != 'gs':
            # In 64-bit mode CS/DS/ES/SS overrides (0x2e/0x3e/0x26/0x36, also branch
            # hints) have no effect on the effective address (Intel SDM Vol. 3A 3.7.4);
            # only FS/GS address via a base. FS stays unsupported, GS uses gs_base.
            if segment == 'fs' or segment not in ('cs', 'ds', 'es', 'ss'):
                raise Unsupported('segmented memory')
            segment = ''
        terms = [constant(mem.disp)]
        for reg, scale in ((mem.base,1),(mem.index,mem.scale)):
            if reg:
                name = ins.reg_name(reg)
                if name=='rip':
                    terms.append(constant(ins.address+ins.size))
                elif name in REGS and REGS[name][1] in (32,64):
                    idx,bits,shift=REGS[name]
                    terms.append(f'(se_reg(c,{idx},{bits},{shift})*{scale})')
                else:
                    raise Unsupported('address register')
        result='('+'+'.join(terms)+')'
        if ins.addr_size==4:
            result=f'((uint64_t)(uint32_t){result})'
        if segment and not effective_only:
            result=f'(c->gs_base+{result})'
        return result

    def value(self, ins, operand):
        if operand.type==x86.X86_OP_IMM:
            return constant(operand.imm)
        if operand.type==x86.X86_OP_REG:
            idx,bits,shift=self.reg(ins,operand)
            return f'se_reg(c,{idx},{bits},{shift})'
        if operand.type==x86.X86_OP_MEM and operand.size in (1,2,4,8):
            return f'se_load(c,{self.addr(ins,operand)},{operand.size})'
        raise Unsupported('operand read')

    def put(self, ins, operand, value):
        if operand.type==x86.X86_OP_REG:
            idx,bits,shift=self.reg(ins,operand)
            return f'se_put(c,{idx},{bits},{shift},{value});'
        if operand.type==x86.X86_OP_MEM and operand.size in (1,2,4,8):
            return f'se_store(c,{self.addr(ins,operand)},{value},{operand.size});'
        raise Unsupported('operand write')

    def xmm(self, ins, operand):
        name=ins.reg_name(operand.reg) if operand.type==x86.X86_OP_REG else ''
        if name.startswith('xmm') and name[3:].isdigit() and int(name[3:])<16:
            return f'c->xmm[{int(name[3:])}]'
        return None

    def vector_read(self,ins,operand,temp,size=16):
        reg=self.xmm(ins,operand)
        if reg:
            return f'memcpy({temp},{reg},16);'
        if operand.type==x86.X86_OP_MEM:
            return f'se_vload(c,{self.addr(ins,operand)},{temp},{size});'
        raise Unsupported('vector read')

    def vector_statement(self,ins):
        n,ops=ins.mnemonic,ins.operands
        if len(ops)<2:
            return None
        dst=self.xmm(ins,ops[0]);src=self.xmm(ins,ops[1])
        if n=='comisd' and dst and len(ops)==2:
            if src:right=f'se_lane({src},0,8)'
            elif ops[1].type==x86.X86_OP_MEM:right=f'se_load(c,{self.addr(ins,ops[1])},8)'
            else:raise Unsupported('COMISD source')
            # Capstone labels this scalar m64 operand as16B in some versions.
            # COMISD encoding always consumes only the low8B, independently
            # checked at the end of a guest region and with RIP-relative load.
            return f'a=se_lane({dst},0,8);b={right};if(se_comisd(c,a,b))return c->error;'
        if n in('ucomiss','comiss') and dst and len(ops)==2:
            if src:right=f'se_lane({src},0,4)'
            elif ops[1].type==x86.X86_OP_MEM and ops[1].size==4:right=f'se_load(c,{self.addr(ins,ops[1])},4)'
            else:raise Unsupported('UCOMISS source')
            return f'a=se_lane({dst},0,4);b={right};if({"se_comiss"if n=="comiss"else"se_ucomiss"}(c,(uint32_t)a,(uint32_t)b))return c->error;'
        if n in ('minss','maxss') and dst and len(ops)==2:
            if src:right=f'se_lane({src},0,4)'
            elif ops[1].type==x86.X86_OP_MEM:right=f'se_load(c,{self.addr(ins,ops[1])},4)'
            else:raise Unsupported('MINSS/MAXSS source')
            return f'a=se_lane({dst},0,4);b={right};{{uint32_t result;if(se_minmaxss(c,(uint32_t)a,(uint32_t)b,{int(n=="minss")},&result))return c->error;se_setlane({dst},0,4,result);}}'
        if n=='divss' and dst and len(ops)==2:
            if src:right=f'se_lane({src},0,4)'
            elif ops[1].type==x86.X86_OP_MEM and ops[1].size==4:right=f'se_load(c,{self.addr(ins,ops[1])},4)'
            else:raise Unsupported('DIVSS source')
            return f'a=se_lane({dst},0,4);b={right};{{uint32_t q;if(se_divss(c,(uint32_t)a,(uint32_t)b,&q))return c->error;se_setlane({dst},0,4,q);}}'
        if n in ('cvtsi2ss','cvtsi2sd') and dst and len(ops)==2:
            if ops[1].size==4 and n=='cvtsi2sd':
                # int32->binary64 is exact: no rounding, no MXCSR status.
                return f'a={self.value(ins,ops[1])};{{int32_t v=(int32_t)(uint32_t)a;double d=(double)v;memcpy(&t,&d,8);}}se_setlane({dst},0,8,t);'
            if ops[1].size not in(4,8):raise Unsupported('scalar signed integer FP source width unverified')
            size=4 if n=='cvtsi2ss' else 8;kind=('SE_FP_I32_F32'if ops[1].size==4 else'SE_FP_I64_F32')if size==4 else 'SE_FP_I64_F64'
            return f'a={self.value(ins,ops[1])};if(se_fp_scalar(c,{kind},a,0,&t))return c->error;se_setlane({dst},0,{size},t);'
        if n in('mulps','subps','addps') and dst and len(ops)==2:
            if n=='subps'and not src:raise Unsupported('SUBPS memory source unverified')
            packed_kind='SE_FP_SUB32'if n=='subps'else'SE_FP_ADD32'if n=='addps'else'SE_FP_MUL32'
            # ADDPS/MULPS/SUBPS are legacy SSE packed forms: a 16-byte aligned memory
            # operand is architectural (#GP otherwise), unlike the *PS "U" movups forms.
            return ((f'if(({self.addr(ins,ops[1])})&15)return c->error=SE_ALIGNMENT;'if ops[1].type==x86.X86_OP_MEM else'')+f'memcpy(va,{dst},16);'+self.vector_read(ins,ops[1],'vb',16)+
                    f'{{uint32_t m=c->mxcsr;for(unsigned j=0;j<4;++j){{a=se_lane(va,j,4);b=se_lane(vb,j,4);if(se_fp_scalar(c,{packed_kind},a,b,&t)){{c->mxcsr=m;return c->error;}}se_setlane(va,j,4,t);}}}}memcpy({dst},va,16);')
        if n in ('mulss','divsd','mulsd','addsd','subsd','addss','subss','sqrtss') and dst and len(ops)==2:
            size=8 if n in('divsd','mulsd','addsd','subsd')else 4;kind='SE_FP_DIV64'if n=='divsd'else'SE_FP_MUL64'if n=='mulsd'else'SE_FP_ADD64'if n=='addsd'else'SE_FP_SUB64'if n=='subsd'else'SE_FP_ADD32'if n=='addss'else'SE_FP_SUB32'if n=='subss'else'SE_FP_SQRT32'if n=='sqrtss'else'SE_FP_MUL32'
            if src:right=f'se_lane({src},0,{size})'
            elif ops[1].type==x86.X86_OP_MEM and ops[1].size==size:right=f'se_load(c,{self.addr(ins,ops[1])},{size})'
            else:raise Unsupported('scalar FP arithmetic source')
            return (f'a={right};b=0;'if n=='sqrtss'else f'a=se_lane({dst},0,{size});b={right};')+f'if(se_fp_scalar(c,{kind},a,b,&t))return c->error;se_setlane({dst},0,{size},t);'
        if n=='pcmpgtd' and dst and len(ops)==2:
            alignment=f'if(({self.addr(ins,ops[1])})&15)return c->error=SE_ALIGNMENT;'if ops[1].type==x86.X86_OP_MEM else''
            return alignment+self.vector_read(ins,ops[1],'vb',16)+f'for(unsigned j=0;j<4;++j){{a=se_lane({dst},j,4);b=se_lane(vb,j,4);se_setlane({dst},j,4,((a^UINT64_C(0x80000000))>(b^UINT64_C(0x80000000)))?UINT32_MAX:0);}}'
        if n=='psrldq'and dst and len(ops)==2 and ops[1].type==x86.X86_OP_IMM:
            count=ops[1].imm&255
            return (f'memcpy(va,{dst},16);for(unsigned j=0;j<16;++j){dst}[j]='+
                    ('0;'if count>=16 else f'j<{16-count}?va[j+{count}]:0;'))
        if n=='pslld'and dst and len(ops)==2 and ops[1].type==x86.X86_OP_IMM:
            count=ops[1].imm&255
            return f'for(unsigned j=0;j<4;++j)se_setlane({dst},j,4,'+('0);'if count>31 else f'se_lane({dst},j,4)<<{count});')
        if n=='psrld'and dst and src and len(ops)==2:
            return f'a=se_lane({src},0,8);for(unsigned j=0;j<4;++j)se_setlane({dst},j,4,a>=32?0:se_lane({dst},j,4)>>a);'
        if n=='cvtps2dq'and dst and len(ops)==2:
            alignment=f'if(({self.addr(ins,ops[1])})&15)return c->error=SE_ALIGNMENT;'if ops[1].type==x86.X86_OP_MEM else''
            return alignment+self.vector_read(ins,ops[1],'va',16)+f'{{uint32_t m=c->mxcsr;for(unsigned j=0;j<4;++j){{a=se_lane(va,j,4);if(se_fp_scalar(c,SE_FP_F32_I32_ROUND,a,0,&t)){{c->mxcsr=m;return c->error;}}se_setlane(vb,j,4,t);}}}}memcpy({dst},vb,16);'
        if n=='cvtdq2ps' and dst and len(ops)==2:
            return self.vector_read(ins,ops[1],'va',16)+f'{{uint32_t m=c->mxcsr;for(unsigned j=0;j<4;++j){{a=se_lane(va,j,4);if(se_fp_scalar(c,SE_FP_I32_F32,a,0,&t)){{c->mxcsr=m;return c->error;}}se_setlane(vb,j,4,t);}}}}memcpy({dst},vb,16);'
        if n=='cvtss2sd' and dst and len(ops)==2:
            if src:right=f'se_lane({src},0,4)'
            elif ops[1].type==x86.X86_OP_MEM and ops[1].size==4:right=f'se_load(c,{self.addr(ins,ops[1])},4)'
            else:raise Unsupported('CVTSS2SD source')
            return f'a={right};if(se_fp_scalar(c,SE_FP_F32_F64,a,0,&t))return c->error;se_setlane({dst},0,8,t);'
        if n=='divps' and dst and len(ops)==2:
            alignment=f'if(({self.addr(ins,ops[1])})&15)return c->error=SE_ALIGNMENT;'if ops[1].type==x86.X86_OP_MEM else''
            return alignment+f'memcpy(va,{dst},16);'+self.vector_read(ins,ops[1],'vb',16)+f'{{uint32_t m=c->mxcsr;for(unsigned j=0;j<4;++j){{a=se_lane(va,j,4);b=se_lane(vb,j,4);if(se_fp_scalar(c,SE_FP_DIV32,a,b,&t)){{c->mxcsr=m;return c->error;}}se_setlane(va,j,4,t);}}}}memcpy({dst},va,16);'
        if n=='cvtdq2pd' and dst and len(ops)==2:
            if not src and not(ops[1].type==x86.X86_OP_MEM and ops[1].size==8):raise Unsupported('CVTDQ2PD source')
            # int32->binary64 is always exact: no rounding, no MXCSR status.
            return self.vector_read(ins,ops[1],'va',8)+f'for(unsigned j=0;j<2;++j){{int32_t v=(int32_t)(uint32_t)se_lane(va,j,4);double d=(double)v;memcpy(&t,&d,8);se_setlane(vb,j,8,t);}}memcpy({dst},vb,16);'
        if n=='cvtsd2ss' and dst and len(ops)==2:
            if src:right=f'se_lane({src},0,8)'
            elif ops[1].type==x86.X86_OP_MEM and ops[1].size==8:right=f'se_load(c,{self.addr(ins,ops[1])},8)'
            else:raise Unsupported('CVTSD2SS source')
            return f'a={right};if(se_fp_scalar(c,SE_FP_F64_F32,a,0,&t))return c->error;se_setlane({dst},0,4,t);'
        if n=='cvtpd2ps' and dst and len(ops)==2:
            alignment=f'if(({self.addr(ins,ops[1])})&15)return c->error=SE_ALIGNMENT;'if ops[1].type==x86.X86_OP_MEM else''
            return alignment+self.vector_read(ins,ops[1],'va',16)+f'memset(vb,0,16);{{uint32_t m=c->mxcsr;for(unsigned j=0;j<2;++j){{a=se_lane(va,j,8);if(se_fp_scalar(c,SE_FP_F64_F32,a,0,&t)){{c->mxcsr=m;return c->error;}}se_setlane(vb,j,4,t);}}}}memcpy({dst},vb,16);'
        if n=='cvtps2pd' and dst and len(ops)==2:
            if not src and not(ops[1].type==x86.X86_OP_MEM and ops[1].size==8):raise Unsupported('CVTPS2PD source')
            return self.vector_read(ins,ops[1],'va',8)+f'{{uint32_t m=c->mxcsr;for(unsigned j=0;j<2;++j){{a=se_lane(va,j,4);if(se_fp_scalar(c,SE_FP_F32_F64,a,0,&t)){{c->mxcsr=m;return c->error;}}se_setlane(vb,j,8,t);}}}}memcpy({dst},vb,16);'
        if n=='cvttss2si' and len(ops)==2:
            if ops[0].type!=x86.X86_OP_REG or ops[0].size not in(4,8):raise Unsupported('CVTTSS2SI destination width unverified')
            if src:right=f'se_lane({src},0,4)'
            elif ops[1].type==x86.X86_OP_MEM and ops[1].size==4:right=f'se_load(c,{self.addr(ins,ops[1])},4)'
            else:raise Unsupported('CVTTSS2SI source')
            kind='SE_FP_F32_I64_TRUNC'if ops[0].size==8 else'SE_FP_F32_I32_TRUNC'
            return f'a={right};if(se_fp_scalar(c,{kind},a,0,&t))return c->error;'+self.put(ins,ops[0],'t')
        if n=='cvttsd2si' and len(ops)==2:
            if ops[0].type!=x86.X86_OP_REG or ops[0].size not in(4,8):raise Unsupported('scalar truncated integer destination width unverified')
            if src:right=f'se_lane({src},0,8)'
            elif ops[1].type==x86.X86_OP_MEM and ops[1].size==8:right=f'se_load(c,{self.addr(ins,ops[1])},8)'
            else:raise Unsupported('CVTTSD2SI source')
            kind='SE_FP_F64_I64_TRUNC'if ops[0].size==8 else'SE_FP_F64_I32_TRUNC'
            return f'a={right};if(se_fp_scalar(c,{kind},a,0,&t))return c->error;'+self.put(ins,ops[0],'t')
        if n in ('movaps','movups','movapd','movupd','movdqa','movdqu'):
            read=self.vector_read(ins,ops[1],'va')
            alignment=''
            if n in ('movaps','movapd','movdqa'):
                for operand in ops:
                    if operand.type==x86.X86_OP_MEM:
                        alignment+=f'if({self.addr(ins,operand)}&15){{c->error=SE_MEMORY;return c->error;}}'
            if dst:
                return alignment+read+f'memcpy({dst},va,16);'
            if ops[0].type==x86.X86_OP_MEM:
                return alignment+read+f'se_vstore(c,{self.addr(ins,ops[0])},va,16);'
        if n in ('movss','movsd') and (dst or src):
            size=4 if n=='movss' else 8
            read=self.vector_read(ins,ops[1],'va',size)
            if dst:
                if src:return read+f'memcpy({dst},va,{size});'
                return read+f'memcpy({dst},va,16);'
            if ops[0].type==x86.X86_OP_MEM:
                return read+f'se_vstore(c,{self.addr(ins,ops[0])},va,{size});'
        if n in ('movd','movq') and (dst or src):
            size=4 if n=='movd' else 8
            if dst:
                if src:
                    return f't=se_lane({src},0,{size}); memset({dst},0,16); se_setlane({dst},0,{size},t);'
                return f't={self.value(ins,ops[1])}; memset({dst},0,16); se_setlane({dst},0,{size},t);'
            return self.put(ins,ops[0],f'se_lane({src},0,{size})')
        logic={'xorps':'^','xorpd':'^','pxor':'^','andps':'&','andpd':'&','pand':'&',
               'orps':'|','orpd':'|','por':'|','andnps':'&','andnpd':'&','pandn':'&'}
        if n in logic and dst:
            # Legacy SSE packed logical forms (ANDPS/ORPS/XORPS/PAND/... ) take an
            # architecturally 16-byte aligned m128 operand: #GP(0) otherwise.
            alignment=f'if(({self.addr(ins,ops[1])})&15)return c->error=SE_ALIGNMENT;'if ops[1].type==x86.X86_OP_MEM else''
            read=alignment+self.vector_read(ins,ops[1],'vb')
            a=f'~{dst}[j]' if n in ('andnps','andnpd','pandn') else f'{dst}[j]'
            return read+f'for(unsigned j=0;j<16;++j){dst}[j]=(uint8_t)({a}{logic[n]}vb[j]);'
        if n in ('pshufd','shufps','shufpd') and dst and len(ops)==3 and ops[2].type==x86.X86_OP_IMM:
            control=ops[2].imm
            read=f'memcpy(va,{dst},16);'+self.vector_read(ins,ops[1],'vb')
            if n=='pshufd':
                return read+''.join(f'memcpy({dst}+{j*4},vb+{((control>>(j*2))&3)*4},4);'for j in range(4))
            if n=='shufps':
                return read+''.join(f'memcpy({dst}+{j*4},{"va" if j<2 else "vb"}+{((control>>(j*2))&3)*4},4);'for j in range(4))
            return read+f'memcpy({dst},va+{(control&1)*8},8);memcpy({dst}+8,vb+{((control>>1)&1)*8},8);'
        if n in ('unpcklps','unpckhps','unpcklpd','unpckhpd') and dst:
            size=4 if n.endswith('ps') else 8;start=0 if n.startswith('unpckl')else 8
            read=f'memcpy(va,{dst},16);'+self.vector_read(ins,ops[1],'vb')
            return read+''.join(f'memcpy({dst}+{j*size*2},va+{start+j*size},{size});memcpy({dst}+{j*size*2+size},vb+{start+j*size},{size});'for j in range(8//size))
        if n in ('movlps','movhps','movlpd','movhpd') and len(ops)==2:
            # Memory forms only: 64-bit half load/store, other half unchanged; fault before mutation.
            half=0 if n in ('movlps','movlpd') else 8
            if dst and ops[1].type==x86.X86_OP_MEM and ops[1].size==8:
                return f'se_vload(c,{self.addr(ins,ops[1])},va,8);if(c->error)return c->error;memcpy({dst}+{half},va,8);'
            if src and ops[0].type==x86.X86_OP_MEM and ops[0].size==8:
                return f'se_vstore(c,{self.addr(ins,ops[0])},{src}+{half},8);'
        if n in ('movhlps','movlhps') and dst and src:
            return f'memcpy(va,{src},16);memcpy({dst}+{0 if n=="movhlps"else 8},va+{8 if n=="movhlps"else 0},8);'
        if n=='movmskps' and src:
            v='|'.join(f'((se_lane({src},{j},4)>>31)<<{j})'for j in range(4))
            return self.put(ins,ops[0],f'({v})')
        return None

    def statement(self, ins):
        for extension in EXTENSIONS:
            code=extension(self,ins)
            # Own block per statement: extension locals never collide.
            if code is not None:return '{'+code+'}'
        n,ops=ins.mnemonic,ins.operands
        no_mpx= n in('bnd jae','bnd jne','bnd ret')
        if no_mpx:n=n.removeprefix('bnd ')
        rep_ret = n == 'repz ret' and bytes(ins.bytes) == b'\xf3\xc3'
        if rep_ret:
            n = 'ret'
        # Accept only implemented LOCK memory operations.
        vector=self.vector_statement(ins)
        if n=='rep stosw' and ins.addr_size==8 and bytes(ins.bytes)==b'\x66\xf3\xab':return 'if(se_rep_stos16(c))return c->error;'
        if n=='rep stosd' and ins.addr_size==8 and bytes(ins.bytes)==b'\xf3\xab':return 'if(se_rep_stos32(c))return c->error;'
        if n=='rep stosq' and ins.addr_size==8 and bytes(ins.bytes)==b'\xf3\x48\xab':return 'if(se_rep_stos64(c))return c->error;'
        if n=='pause':return 'if(se_pause(c))return c->error;'
        locked=0xf0 in ins.prefix
        if locked and n in ('lock cmpxchg','lock dec','lock inc','lock xadd'):
            n=n.removeprefix('lock ')
        if (locked and not (n in ('cmpxchg','dec','inc','xadd') and ops[0].type==x86.X86_OP_MEM)) or (vector is None and not no_mpx and not rep_ret and any(p in (0xf2,0xf3) for p in ins.prefix)):
            raise Unsupported('lock/rep prefix')
        if vector is not None:
            return vector
        if n=='ret':
            return 'return se_ret(c);'
        if n in ('int3','ud2'):
            return 'return c->error=SE_TRAP;'
        if n=='call':
            if ops[0].type==x86.X86_OP_IMM:
                return f'a=se_call_static(c,{constant(ops[0].imm)},{constant(ins.address+ins.size)});if(a)return c->error?c->error:(int)a;'
            return f't={self.value(ins,ops[0])}; if(c->error)return c->error; a=se_call(c,t,{constant(ins.address+ins.size)});if(a)return c->error?c->error:(int)a;'
        if n=='nop':
            return ';'
        if n=='prefetchw'and len(ops)==1 and ops[0].type==x86.X86_OP_MEM:
            return '; /* architectural nonfaulting cache hint; no guest memory access */'
        if n in ('lfence','mfence','sfence'):
            return f'if(se_fence(c,{dict(lfence=0,mfence=1,sfence=2)[n]}))return c->error;'
        if n in ('cpuid','xgetbv'):
            return f'if(se_{n}(c))return c->error;'
        if n in ('cdq','cqo','cwd','cdqe','cwde','cbw'):
            if n in ('cdq','cqo','cwd'):
                bits={'cwd':16,'cdq':32,'cqo':64}[n]
                return f'se_put(c,2,{bits},0,0-(se_reg(c,0,{bits},0)>>{bits-1}));'
            source={'cdqe':32,'cwde':16,'cbw':8}[n]
            return f'se_put(c,0,{source*2},0,se_sext(se_reg(c,0,{source},0),{source}));'
        if n=='jmp':
            if ops[0].type!=x86.X86_OP_IMM:
                targets=self.local_indirect_targets.get(ins.address,())
                if targets:
                    cases=''.join(f'case {constant(p)}:goto L_{p:x};'for p in targets)
                    return f't={self.value(ins,ops[0])};if(c->error)return c->error;switch(t){{{cases}default:return se_tail(c,t);}}'
                return f't={self.value(ins,ops[0])};if(c->error)return c->error;return se_tail(c,t);'
            if ops[0].imm in self.tails:
                return f'return se_tail_static(c,{constant(ops[0].imm)});'
            return f'goto L_{ops[0].imm:x};'
        if n.startswith('j') and n[1:] in CONDS:
            if ops[0].imm in self.tails:
                return f'if(se_cond(c,{CONDS[n[1:]]}))return se_tail_static(c,{constant(ops[0].imm)});'
            return f'if(se_cond(c,{CONDS[n[1:]]}))goto L_{ops[0].imm:x};'
        if n.startswith('set') and n[3:] in CONDS and len(ops)==1:
            return self.put(ins,ops[0],f'se_cond(c,{CONDS[n[3:]]})')
        if n.startswith('cmov') and n[4:] in CONDS and len(ops)==2:
            # x86-64: a false CMOVcc still performs the 32-bit register write,
            # i.e. the destination is zero-extended even when nothing is moved.
            if ops[0].type==x86.X86_OP_REG and ops[0].size==4:
                di, db, dsh = self.reg(ins, ops[0])
                return (f't={self.value(ins,ops[1])};a=se_reg(c,{di},{db},{dsh});'
                        + self.put(ins, ops[0], f'se_cond(c,{CONDS[n[4:]]})?t:a'))
            return f't={self.value(ins,ops[1])}; if(se_cond(c,{CONDS[n[4:]]})){{{self.put(ins,ops[0],"t")}}}'
        if n=='lea' and len(ops)==2 and ops[1].type==x86.X86_OP_MEM:
            return self.put(ins,ops[0],self.addr(ins,ops[1],effective_only=True))
        if n in ('mov','movabs','movzx','movsx','movsxd') and len(ops)==2:
            v=self.value(ins,ops[1])
            if n in ('movsx','movsxd'):
                v=f'se_sext({v},{ops[1].size*8})'
            return self.put(ins,ops[0],v)
        if n in ('push','pop') and len(ops)==1 and ops[0].size==8:
            if n=='push':
                return f't={self.value(ins,ops[0])}; c->r[4]-=8; se_store(c,c->r[4],t,8);'
            # x86 POP [RSP+disp] calculates address AFTER RSP increment.
            return f't=se_load(c,c->r[4],8); c->r[4]+=8; {self.put(ins,ops[0],"t")}'
        if not ops or ops[0].size not in (1,2,4,8):
            raise Unsupported(n)
        bits=ops[0].size*8
        if n in ('bts','btr') and len(ops)==2 and ops[0].type==x86.X86_OP_REG and bits in(32,64) and (ops[1].type==x86.X86_OP_IMM or (ops[1].type==x86.X86_OP_REG and ops[1].size==ops[0].size)):
            modified='a|(UINT64_C(1)<<b)'if n=='bts'else'a&~(UINT64_C(1)<<b)'
            return (f'a={self.value(ins,ops[0])};b={self.value(ins,ops[1])}&{bits-1};'
                    'c->flags=(c->flags&~(uint64_t)CF)|((a>>b)&1);'
                    'c->defined_flags=(c->defined_flags&~(uint64_t)(OF|SF|AF|PF))|CF;'+self.put(ins,ops[0],modified))
        if n=='bt' and len(ops)==2 and ops[0].type==x86.X86_OP_REG:
            return (f'a={self.value(ins,ops[0])};b={self.value(ins,ops[1])}&{bits-1};'
                    'c->flags=(c->flags&~(uint64_t)CF)|((a>>b)&1);'
                    'c->defined_flags=(c->defined_flags&~(uint64_t)(OF|SF|AF|PF))|CF;')
        if n=='cmpxchg' and locked and len(ops)==2 and ops[1].type==x86.X86_OP_REG:
            if bits not in (8,16,32,64):
                raise Unsupported('LOCK CMPXCHG accumulator width unverified')
            # 8/16: check_atomic816_native.c (AL/AX partial write-back); 32/64: check_atomic32_native.c.
            return (f'a=se_reg(c,0,{bits},0);b={self.value(ins,ops[1])};'
                    f't=se_atomic(c,{self.addr(ins,ops[0])},a,b,{ops[0].size},0);'
                    f'if(c->error)return c->error;(void)se_sub(c,a,t,{bits});'
                    f'if(a!=t)se_put(c,0,{bits},0,t);')
        if n=='xadd' and locked and len(ops)==2 and ops[1].type==x86.X86_OP_REG:
            if bits!=32:raise Unsupported('LOCK XADD operand width unverified')
            return (f'b={self.value(ins,ops[1])};a=se_atomic_delta32(c,{self.addr(ins,ops[0])},(uint32_t)b);'
                    f'if(c->error)return c->error;(void)se_add(c,a,b,32);{self.put(ins,ops[1],"a")}')
        if n in ('inc','dec') and locked:
            if bits!=32:raise Unsupported('LOCK INC/DEC operand width unverified')
            delta='UINT32_MAX'if n=='dec'else '1'
            return (f'a=se_atomic_delta32(c,{self.addr(ins,ops[0])},{delta});'
                    f'if(c->error)return c->error;(void)se_incdec(c,a,32,{int(n=="dec")});')
        if n=='xchg' and len(ops)==2 and ops[1].type==x86.X86_OP_REG:
            if ops[0].type==x86.X86_OP_MEM:
                return (f'b={self.value(ins,ops[1])};t=se_atomic(c,{self.addr(ins,ops[0])},0,b,{ops[0].size},1);'
                        f'if(c->error)return c->error;{self.put(ins,ops[1],"t")}')
            if ops[0].type==x86.X86_OP_REG:
                return f'a={self.value(ins,ops[0])};b={self.value(ins,ops[1])};'+self.put(ins,ops[0],'b')+self.put(ins,ops[1],'a')
        if n in ('add','sub','adc','sbb','and','or','xor','cmp','test') and len(ops)==2:
            a,b=self.value(ins,ops[0]),self.value(ins,ops[1])
            # Read first, then write: aliasing source/destination addresses stay intact.
            if n in ('adc','sbb'):
                expr=f'se_carry(c,a,b,{bits},{int(n=="sbb")})'
            elif n in ('add','sub','cmp'):
                expr=f'se_{"sub" if n=="cmp" else n}(c,a,b,{bits})'
            else:
                op={'and':'&','or':'|','xor':'^','test':'&'}[n]
                expr=f'se_logic(c,a{op}b,{bits})'
            tail=f'(void){expr};' if n in ('cmp','test') else self.put(ins,ops[0],expr)
            return f'a={a}; b={b}; if(c->error)return c->error; {tail}'
        if n=='bswap' and len(ops)==1 and ops[0].type==x86.X86_OP_REG and bits in (32,64):
            # Flags are unaffected; the r32 form zero-extends like any r32 write.
            a=self.value(ins,ops[0])
            return self.put(ins,ops[0],f'(uint64_t)__builtin_bswap32((uint32_t)({a}))' if bits==32 else f'__builtin_bswap64((uint64_t)({a}))')
        if n in ('not','neg','inc','dec') and len(ops)==1:
            a=self.value(ins,ops[0])
            v=f'~({a})' if n=='not' else f'se_sub(c,0,{a},{bits})' if n=='neg' else f'se_incdec(c,{a},{bits},{int(n=="dec")})'
            return self.put(ins,ops[0],v)
        if n in ('shl','sal','shr','sar') and len(ops)==2:
            return self.put(ins,ops[0],f'se_shift(c,{self.value(ins,ops[0])},{self.value(ins,ops[1])},{bits},{dict(shl=0,sal=0,shr=1,sar=2)[n]})')
        if n in ('rol','ror') and len(ops)==2:
            return self.put(ins,ops[0],f'se_rotate(c,{self.value(ins,ops[0])},{self.value(ins,ops[1])},{bits},{int(n=="ror")})')
        if n=='idiv'and len(ops)==1 and bits in(32,64):
            return f'if(se_idiv(c,{self.value(ins,ops[0])},{bits}))return c->error;'
        if n=='div' and len(ops)==1:
            return f'if(se_div(c,{self.value(ins,ops[0])},{bits}))return c->error;'
        if n in ('bsr','bsf'):
            source=self.value(ins,ops[1]);write=self.put(ins,ops[0],'result')
            return ('{uint64_t source='+source+';uint64_t result=se_'+n+'(c,source);if(source){'+write+'}}')
        if n=='mul' and len(ops)==1 and bits==32 and ops[0].type in (x86.X86_OP_REG,x86.X86_OP_MEM):
            return f'a={self.value(ins,ops[0])}; if(c->error)return c->error; if(se_mul32(c,(uint32_t)a))return c->error;'
        if n=='mul' and len(ops)==1 and bits==64 and ops[0].type==x86.X86_OP_REG:
            return f'if(se_mul64(c,{self.value(ins,ops[0])}))return c->error;'
        if n=='mul' and len(ops)==1 and bits==64 and ops[0].type==x86.X86_OP_MEM:
            # Load (and fault) before any register/flag effect, then the verified register form.
            return f'a={self.value(ins,ops[0])}; if(c->error)return c->error; if(se_mul64(c,a))return c->error;'
        if n=='imul' and len(ops)==1 and bits in (32,64) and ops[0].type in (x86.X86_OP_REG,x86.X86_OP_MEM):
            return f'a={self.value(ins,ops[0])}; if(c->error)return c->error; if(se_imul1(c,a,{bits}))return c->error;'
        if n=='imul' and len(ops) in (2,3) and bits in (16,32,64):
            a,b=(ops[0],ops[1]) if len(ops)==2 else (ops[1],ops[2])
            return self.put(ins,ops[0],f'se_imul(c,{self.value(ins,a)},{self.value(ins,b)},{bits})')
        raise Unsupported(n)

    # --- "play" profile (CODEGEN10): per-block step accounting -----------------
    # Interior instructions may only use these runtime helpers: none of them
    # reads c->rip/c->steps, calls out, or yields. Only the *memory* and FP
    # compare helpers can set c->error (checked late, exactly like the legacy
    # boundary would); the rest are pure state transforms that cannot fault.
    PLAY_PURE=frozenset(('se_reg','se_put','se_cond','se_logic','se_sub','se_add','se_shift',
                         'se_incdec','se_sext','se_carry','se_rotate','se_lane','se_setlane','se_imul'))
    # May set c->error (bad guest address, alignment, unsupported FP state, #DE):
    # none of these reads or writes c->rip/c->steps or reaches a scheduler boundary.
    PLAY_FAULTING=frozenset(('se_load','se_store','se_vload','se_vstore','se_ptr','se_atomic','se_atomic_delta32',
                             'se_fp_scalar','se_comiss','se_ucomiss','se_comisd','se_ucomisd','se_divss',
                             'se_minmaxss','se_minmaxps64','se_cmpps64','se_zen4_rsqrt','se_div','se_fence'))
    PLAY_TOKENS=frozenset(('memcpy','memset','UINT64_C','UINT32_C','INT64_C','INT32_C','__atomic_fetch_add'))
    _PLAY_CALL=_re.compile(r'\b([A-Za-z_][A-Za-z_0-9]*)\s*\(')
    _PLAY_KW=frozenset(('if','for','while','switch','return','sizeof'))
    _PLAY_RET=_re.compile(r'return[^;]*;')

    def play_class(self, ins, text):
        """'pure' | 'mem' | None (None: instruction must END its play block)."""
        if not text or 'c->rip' in text or 'c->steps' in text or 'goto' in text:
            return None
        if any(r not in ('return c->error;','return c->error=SE_ALIGNMENT;','return c->error=SE_MEMORY;')
               for r in self._PLAY_RET.findall(text)):
            return None
        calls={x for x in self._PLAY_CALL.findall(text) if x not in self._PLAY_KW}
        if not calls<=(self.PLAY_PURE|self.PLAY_FAULTING|self.PLAY_TOKENS):return None
        if 'c->error' in _re.sub(r'if\(c->error\)return c->error;|c->error=SE_(ALIGNMENT|MEMORY);|return c->error;','',text):
            return None
        if calls&self.PLAY_FAULTING or 'SE_ALIGNMENT' in text or 'SE_MEMORY' in text:return 'mem'
        # A pure statement may drop its (always false) error check; any other
        # bare return keeps the memory-style landing pad.
        return 'pure' if 'return' not in text.replace('if(c->error)return c->error;','') else 'mem'

    def emit_play(self, multi_entry=False, min_block=1, lean=False):
        """Opt-in play profile. Every guarded block pre-accounts its steps once
        (se_play_enter64 proves no observer/trace/scheduler event can occur) and
        stores RIP only where it can be observed; the ordinary per-instruction
        boundary is kept verbatim for the unproved (slow) case. Faults leave the
        exact state the legacy boundary would: see PX_/PF_ landing pads."""
        if not self.prefix_stops.issubset(self.instructions):
            raise Unsupported('prefix boundary is not an instruction')
        instruction_pcs=set(self.instructions)
        text={};klass={}
        for pc,ins in self.instructions.items():
            if pc in self.untranslated or pc in self.prefix_stops:
                klass[pc]=None;continue
            text[pc]=self.statement(ins);klass[pc]=self.play_class(ins,text[pc])
        def block_end(pc,ins):
            n=ins.mnemonic.lower();tokens=n.split()
            return (klass.get(pc) is None
                    or any(t in ('call','ret','int3','ud2','syscall','sysenter','cpuid','xgetbv')
                           or t.startswith(('j','loop','rep')) for t in tokens)
                    or n in ('movsb','movsw','movsd','movsq','stosb','stosw','stosd','stosq',
                             'lodsb','lodsw','lodsd','lodsq','scasb','scasw','scasd','scasq',
                             'cmpsb','cmpsw','cmpsd','cmpsq'))
        leaders={self.address}
        for pc,ins in self.instructions.items():
            n=ins.mnemonic.lower();next_pc=pc+ins.size
            if block_end(pc,ins) and next_pc in instruction_pcs:leaders.add(next_pc)
            if any(t.startswith(('j','loop')) for t in n.split()) and ins.operands and ins.operands[0].type==x86.X86_OP_IMM:
                if ins.operands[0].imm in instruction_pcs:leaders.add(ins.operands[0].imm)
            for target in self.local_indirect_targets.get(pc,()):
                if target in instruction_pcs:leaders.add(target)
        info={}   # pc -> (index in block, block length)
        for start in sorted(leaders):
            if start not in instruction_pcs:continue
            walk=[];pc=start
            while pc in instruction_pcs:
                ins=self.instructions[pc];walk.append(pc);next_pc=pc+ins.size
                if block_end(pc,ins) or next_pc not in instruction_pcs or next_pc in leaders:break
                pc=next_pc
            for k,w in enumerate(walk):info[w]=(k,len(walk))
        lines=[f'int {self.name}(SeCpu *c) {{','uint64_t a,b,t; uint8_t va[16],vb[16];','int se_pf64=0;']
        if multi_entry:
            lines.append('switch(c->rip){')
            lines.extend(f'case {constant(pc)}:goto L_{pc:x};' for pc in sorted(self.instructions))
            lines += ['default:return c->error=SE_TARGET;','}']
        else:
            lines.append(f'goto L_{self.address:x};')
        pads=[]
        for pc,ins in sorted(self.instructions.items()):
            k,n=info.get(pc,(0,1))
            final=(k==n-1)
            lines.append(f'L_{pc:x}:')
            if pc in self.prefix_stops:
                lines += [f'c->rip={constant(pc)};','if(c->error)return c->error;',
                          'return c->error=SE_TARGET; /* explicit pre-instruction prefix boundary */']
                continue
            if n<min_block and pc not in self.untranslated:
                # Short block: the legacy boundary is as cheap as the proof. Exact legacy text.
                lines += [f'c->rip={constant(pc)};',f'se_instruction_observe64(c,{constant(pc)});','if(se_step(c))return c->error;',text[pc]]
                if self.instructions[pc].mnemonic not in ('ret','bnd ret','repz ret','jmp','int3','ud2'):
                    lines.append(f'goto L_{pc+ins.size:x};')
                continue
            if pc in leaders or info.get(pc) is None:
                lines.append(f'se_pf64=se_play_enter64(c,{n},se_shadow_platform64(c));')
            if final:
                lines.append(f'c->rip={constant(pc)};')
                lines.append(f'if(__builtin_expect(!se_pf64,0)&&se_play_slow64(c,{constant(pc)}))return c->error;')
            elif lean:
                # CODEGEN13: the unproved arm is one call to the per-TU legacy boundary.
                lines.append(f'if(__builtin_expect(!se_pf64,0))if(se_play_legacy64(c,{constant(pc)}))return c->error;')
            else:
                lines.append(f'if(__builtin_expect(!se_pf64,0)){{c->rip={constant(pc)};if(se_play_slow64(c,{constant(pc)}))return c->error;}}')
            if pc in self.untranslated:
                lines.append('return c->error=SE_TARGET; /* untranslated instruction */')
                continue
            body=text[pc]
            cls=klass[pc]
            if final or cls is None:
                lines.append(body)
            else:
                if cls=='pure':body=body.replace('if(c->error)return c->error;','')
                else:
                    body=body.replace('return c->error=SE_ALIGNMENT;',f'{{c->error=SE_ALIGNMENT;goto PX_{pc:x};}}')
                    body=body.replace('return c->error=SE_MEMORY;',f'{{c->error=SE_MEMORY;goto PX_{pc:x};}}')
                    body=body.replace('return c->error;',f'goto PX_{pc:x};')
                lines.append(body)
                rem=n-1-k
                nxt=pc+ins.size
                if cls=='mem':
                    lines.append(f'if(se_pf64&&__builtin_expect(c->error,0))goto PF_{pc:x};')
                    pads.append(f'PF_{pc:x}:c->rip={constant(nxt)};c->steps-={rem};return c->error;')
                    pads.append(f'PX_{pc:x}:if(se_pf64){{c->rip={constant(pc)};c->steps-={rem};}}return c->error;')
            if pc not in self.untranslated and ins.mnemonic not in ('ret','bnd ret','repz ret','jmp','int3','ud2'):
                lines.append(f'goto L_{pc+ins.size:x};')
        lines += pads
        lines += ['}']
        return '\n'.join(lines)

    def emit(self, multi_entry=False, block_safepoint=False, register_spans=False, block_play=False, block_locals=False, play_lean=False):
        if block_locals:
            if block_safepoint or register_spans or block_play:raise Unsupported('block_locals excludes block guard/register spans/block_play')
            from block_locals64 import emit_locals64
            return emit_locals64(self,multi_entry=multi_entry,min_block=int(block_locals) if block_locals is not True else 1)
        if block_play:
            if block_safepoint or register_spans:raise Unsupported('block_play excludes block guard/register spans')
            return self.emit_play(multi_entry=multi_entry,min_block=int(block_play) if block_play is not True else 1,lean=bool(play_lean))
        # Generation-time opt-in: default bodies retain the ordinary observer
        # boundary text without optional guard locals, CFG scans or headers.
        if not self.prefix_stops.issubset(self.instructions):
            raise Unsupported('prefix boundary is not an instruction')
        block_lengths={}
        if block_safepoint:
            instruction_pcs=set(self.instructions)
            leaders={self.address}
            def block_end(ins):
                n=ins.mnemonic.lower();tokens=n.split()
                return (any(token in ('call','ret','int3','ud2','syscall','sysenter','cpuid','xgetbv')
                            or token.startswith(('j','loop','rep')) for token in tokens)
                        or n in ('movsb','movsw','movsd','movsq','stosb','stosw','stosd','stosq',
                                 'lodsb','lodsw','lodsd','lodsq','scasb','scasw','scasd','scasq',
                                 'cmpsb','cmpsw','cmpsd','cmpsq'))
            for pc,ins in self.instructions.items():
                n=ins.mnemonic.lower();next_pc=pc+ins.size
                if block_end(ins) and next_pc in instruction_pcs:leaders.add(next_pc)
                if any(token.startswith(('j','loop')) for token in n.split()) and ins.operands and ins.operands[0].type==x86.X86_OP_IMM:
                    if ins.operands[0].imm in instruction_pcs:leaders.add(ins.operands[0].imm)
                for target in self.local_indirect_targets.get(pc,()):
                    if target in instruction_pcs:leaders.add(target)
            for start in leaders:
                if start not in instruction_pcs:continue
                pc=start;count=0
                while pc in instruction_pcs:
                    ins=self.instructions[pc];count+=1
                    next_pc=pc+ins.size
                    if block_end(ins) or next_pc not in instruction_pcs or next_pc in leaders:break
                    pc=next_pc
                block_lengths[start]=count
        spans={}
        if register_spans:
            from register_span64 import plan_register_spans64
            spans=plan_register_spans64(self)
        lines=[f'int {self.name}(SeCpu *c) {{', 'uint64_t a,b,t; uint8_t va[16],vb[16];']
        block_guard='#if defined(SE64_INLINE_SAFEPOINT)'+(' && defined(SE64_BLOCK_OBSERVER_GUARD)' if multi_entry else '')
        if block_safepoint:
            # An interior external entry starts with a false proof. Until a real
            # CFG leader recomputes it, every boundary takes the ordinary path.
            lines += [block_guard,'int se_fast_block64=0;',
                      '#ifdef SE64_BLOCK_OBSERVER_GUARD',
                      'const int se_guard_observer64=se_block_observer_enabled64();',
                      '#endif','#endif']
        if multi_entry:
            lines.append('switch(c->rip){')
            lines.extend(f'case {constant(pc)}:goto L_{pc:x};' for pc in sorted(self.instructions))
            lines += ['default:return c->error=SE_TARGET;', '}']
        else:
            lines.append(f'goto L_{self.address:x};')
        for pc,ins in sorted(self.instructions.items()):
            if pc in self.prefix_stops:
                lines += [f'L_{pc:x}:',f'c->rip={constant(pc)};',
                          'if(c->error)return c->error;',
                          'return c->error=SE_TARGET; /* explicit pre-instruction prefix boundary */']
                continue
            lines += [f'L_{pc:x}:']
            if pc in spans:
                from register_span64 import emit_register_span64
                fast,next_pc=emit_register_span64(self,spans[pc])
                lines += fast
                if block_safepoint:
                    # A span can bypass a block leader. Its successor must not
                    # reuse a stale proof from a previously executed block.
                    lines += [block_guard,'se_fast_block64=0;','#endif']
                lines += [f'goto L_{next_pc:x};','}']
            lines += [f'c->rip={constant(pc)};']
            if pc in block_lengths:
                lines += [block_guard,
                          (f'se_fast_block64=se_guard_observer64?se_step_block_fast64(c,{block_lengths[pc]}):0;' if multi_entry else
                           f'se_fast_block64=se_step_block_fast64(c,{block_lengths[pc]});'),
                          '#endif']
            if block_safepoint:
                # Share the complete observer/step slow path. An always-inline
                # se_step at every guarded instruction otherwise duplicates a
                # large fallback on ARM, defeating code-locality gains.
                lines += ['#if defined(SE64_INLINE_SAFEPOINT) && defined(SE64_BLOCK_OBSERVER_GUARD)',
                          f'if(se_guard_observer64&&se_fast_block64?se_step_preaccounted64(c):se_block_slow_boundary64(c,{constant(pc)}))return c->error;',
                          '#else']
            lines += [f'se_instruction_observe64(c,{constant(pc)});']
            if not block_safepoint:
                lines.append('if(se_step(c))return c->error;')
            else:
                lines += [block_guard,
                          'if(se_fast_block64?se_step_preaccounted64(c):se_step(c))return c->error;',
                          '#else','if(se_step(c))return c->error;','#endif','#endif']
            lines += [
                      'return c->error=SE_TARGET; /* untranslated instruction */'if pc in self.untranslated else self.statement(ins)]
            if pc not in self.untranslated and ins.mnemonic not in ('ret','bnd ret','repz ret','jmp','int3','ud2'):
                lines.append(f'goto L_{pc+ins.size:x};')
        lines += ['}']
        return '\n'.join(lines)


def select(image, seeds, limit=32, max_instructions=64, allow_calls=False):
    accepted, rejected = [], Counter()
    included={}
    bounds={lo:hi for lo,hi,_ in image.unwind_ranges()}
    for address in sorted(set(seeds)):
        try:
            fn=Function(image,address,bounds.get(address),max_instructions=max_instructions,allow_calls=allow_calls)
            if len(fn.instructions)<2:
                rejected['trivial return/padding']+=1
                continue
            closure={address:fn};todo=list(fn.calls)
            while todo:
                target=todo.pop()
                if target in closure:continue
                if len(closure)>=32:raise Unsupported('call closure budget')
                dep=included.get(target) or Function(image,target,bounds.get(target),max_instructions=max_instructions,allow_calls=allow_calls)
                closure[target]=dep;todo.extend(dep.calls)
            accepted.append(fn);included.update(closure)
            if len(accepted)>=limit:
                break
        except Unsupported as exc:
            rejected[str(exc)] += 1
    return accepted, dict(rejected), [included[a]for a in sorted(included)]

EXTENSIONS=_load_extensions()
