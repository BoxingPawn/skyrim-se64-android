"""round21:se64-glm-simdfp packed/scalar SSE FP forms the base lifter rejects.

Claims (proved Unsupported by simdfp_cases.py with lift.EXTENSIONS emptied):
MAXPS/MINPS (xmm and aligned m128), MINSD/MAXSD, CMPccPS/CMPccSS for the eight
architectural predicates, UCOMISD (QNaN does not set IE, SNaN does), SUBPS with
memory source (16-byte aligned like ADDPS), ADDPD/SUBPD/MULPD (SE_FP_ADD64/
SUB64/MUL64 per lane, MXCSR restored on stop), SQRTPS (SE_FP_SQRT32 per lane)
and CVTTPS2DQ (SE_FP_F32_I32_TRUNC per lane).  MINPD/MAXPD are not claimed.

MXCSR profile: round-to-nearest, all exceptions masked, DAZ/FTZ clear; anything
else stops with SE_TRAP before any guest state changes.  MAXPS/MINPS (root 2026-11-01)
use minmaxps64.h with full SDM semantics (per-lane NaN -> source2+IE, DAZ, DE,
partial masks, #XM stop), verified against native x86.  CMPcc implements the x86 unordered rules exactly: QNaN does
not set IE, SNaN sets IE (masked delivery), denormals stop.  DIVPS needs a
SE_FP_DIV32 bridge kind that does not exist yet (proposal only, see result.json).
"""
from capstone import x86
from lift import Unsupported

HEADERS = {'minmaxps64.h': ('se_minmaxps64(',), 'minmaxsd64.h': ('se_minmaxsd64(',), 'cmpps64.h': ('se_cmpps64(',)}

_PREDICATES = {'eq': 0, 'lt': 1, 'le': 2, 'unord': 3, 'neq': 4, 'nlt': 5, 'nle': 6, 'ord': 7}
# RN, all masked, DAZ/FTZ clear (guest FP control profile, mirrors se_comisd).
_PROFILE = ('if((c->mxcsr&UINT32_C(0xffff8040))||(c->mxcsr&0x1f80)!=0x1f80)'
            'return c->error=SE_TRAP;')


def _align(fn, ins, operand):
    """Legacy SSE non-'u' m128 operands require 16-byte alignment."""
    if operand.type != x86.X86_OP_MEM:
        return ''
    return f'if(({fn.addr(ins, operand)})&15)return c->error=SE_ALIGNMENT;'


def _scalar_source(fn, ins, operand, size):
    reg = fn.xmm(ins, operand)
    if reg:
        return f'se_lane({reg},0,{size})'
    if operand.type == x86.X86_OP_MEM and operand.size in ((4, 16) if size == 4 else (8, 16)):
        # Capstone labels scalar SSE memory operands as 16B in some versions.
        return f'se_load(c,{fn.addr(ins, operand)},{size})'
    raise Unsupported(f'{ins.mnemonic.upper()} source width unverified')


def _minmax32(minimum, dst):
    pick = 'less?a:b' if minimum else 'less?b:a'
    return ('for(unsigned j=0;j<4;++j){a=se_lane(va,j,4);b=se_lane(vb,j,4);'
            'uint64_t aa=a&UINT32_C(0x7fffffff),bb=b&UINT32_C(0x7fffffff);'
            'if((aa&&aa<UINT32_C(0x00800000))||(bb&&bb<UINT32_C(0x00800000))||'
            'aa>UINT32_C(0x7f800000)||bb>UINT32_C(0x7f800000))return c->error=SE_TRAP;'
            'if(a==b||(!aa&&!bb))t=b;'
            'else{int less=((a^b)&UINT32_C(0x80000000))?!!(a>>31):((a>>31)?a>b:a<b);'
            't=' + pick + ';}'
            'se_setlane(va,j,4,t);}'
            'memcpy(' + dst + ',va,16);')


def _minmax64(minimum, dst, right):
    """MINSD/MAXSD with masked exceptions: any NaN operand returns the source
    and sets IE; denormal operands (DAZ off by profile) compare as numbers and
    set DE; equal values and both-zero return the source."""
    pick = 'less?a:b' if minimum else 'less?b:a'
    return ('a=se_lane(' + dst + ',0,8);b=' + right + ';'
            '{uint64_t aa=a&UINT64_C(0x7fffffffffffffff),bb=b&UINT64_C(0x7fffffffffffffff);'
            'if(aa>UINT64_C(0x7ff0000000000000)||bb>UINT64_C(0x7ff0000000000000)){c->mxcsr|=1u;t=b;}'
            'else{if((aa&&aa<UINT64_C(0x0010000000000000))||(bb&&bb<UINT64_C(0x0010000000000000)))c->mxcsr|=2u;'
            'if(a==b||(!aa&&!bb))t=b;'
            'else{int less=((a^b)&UINT64_C(0x8000000000000000))?!!(a>>63):((a>>63)?a>b:a<b);'
            't=' + pick + ';}}}'
            'se_setlane(' + dst + ',0,8,t);')


_CMP_LANE = ('{a=se_lane(va,j,4);b=se_lane(vb,j,4);'
             'uint64_t aa=a&UINT32_C(0x7fffffff),bb=b&UINT32_C(0x7fffffff);'
             'if((aa&&aa<UINT32_C(0x00800000))||(bb&&bb<UINT32_C(0x00800000)))return c->error=SE_TRAP;'
             'int un=aa>UINT32_C(0x7f800000)||bb>UINT32_C(0x7f800000);'
             'if(un)return c->error=SE_TRAP; /* NaN inputs: explicit stop, see module docstring */'
             'int eq=!un&&(a==b||(!aa&&!bb));'
             'int lt=!un&&(((a^b)&UINT32_C(0x80000000))?!!(a>>31):((a>>31)?a>b:a<b));'
             'int le=lt||eq;int r=EXPR;'
             'se_setlane(va,j,4,r?UINT32_MAX:0);}')
_CMP_EXPR = {0: 'eq', 1: 'lt', 2: 'le', 3: 'un', 4: '!eq', 5: '!lt', 6: '!le', 7: '!un'}


def statement(fn, ins):
    n, ops = ins.mnemonic, ins.operands
    if len(ops) < 2:
        return None
    dst = fn.xmm(ins, ops[0])
    if dst is None:
        return None
    src = fn.xmm(ins, ops[1])
    if n in ('maxps', 'minps'):
        if src is None and (ops[1].type != x86.X86_OP_MEM or ops[1].size != 16):
            raise Unsupported(f'{n.upper()} source width unverified')
        # Full SDM semantics per lane (NaN/DAZ/DE/partial masks), minmaxps64.h; root 2026-11-01:
        # the original reads an uninitialized 4th stack lane at 0x140a8f262 during the new-game load.
        return (_align(fn, ins, ops[1]) + fn.vector_read(ins, ops[1], 'vb', 16)
                + f'if(se_minmaxps64(c,{dst},vb,{1 if n == "minps" else 0}))return c->error;')
    if n in ('maxsd', 'minsd'):
        # Full SDM semantics (NaN/DAZ/DE/partial masks), minmaxsd64.h (root 2026-11-01).
        return f'if(se_minmaxsd64(c,{dst},{_scalar_source(fn, ins, ops[1], 8)},{1 if n == "minsd" else 0}))return c->error;'
    if n in ('maxpd', 'minpd'):
        raise Unsupported('MINPD/MAXPD not in this slice')
    if n.startswith('cmp') and n[3:-2] in _PREDICATES and n[-2:] in ('ps', 'ss'):
        predicate, lanes = _PREDICATES[n[3:-2]], 4 if n.endswith('ps') else 1
        want = (4, 16) if lanes == 1 else (16,)
        if src is None and (ops[1].type != x86.X86_OP_MEM or ops[1].size not in want):
            raise Unsupported(f'{n.upper()} source width unverified')
        # Full SDM semantics (DAZ/DE, signaling vs quiet predicates, #XM), cmpps64.h (root
        # 2026-11-01). CMPSS m32 reads exactly 4 bytes (the old form read 16).
        read = fn.vector_read(ins, ops[1], 'vb', 16) if lanes == 4 or src is not None else \
            'memset(vb,0,16);' + fn.vector_read(ins, ops[1], 'vb', 4)
        return (_align(fn, ins, ops[1]) if lanes == 4 else '') + read + \
            f'if(se_cmpps64(c,{dst},vb,{predicate},{lanes}))return c->error;'
    if n == 'ucomisd':
        # runtime.h se_ucomisd: full SoftFloat compare verified against native x86
        # (DAZ/DE, QNaN quiet, SNaN IE, partial masks, #XM stop) - root 2026-11-01.
        return f'a=se_lane({dst},0,8);b={_scalar_source(fn, ins, ops[1], 8)};if(se_ucomisd(c,a,b))return c->error;'
    if n == 'subps' and src is None:
        # Register form already exists in lift.py; only the m128 source is new.
        if ops[1].type != x86.X86_OP_MEM or ops[1].size != 16:
            raise Unsupported('SUBPS source width unverified')
        return (_align(fn, ins, ops[1]) + f'memcpy(va,{dst},16);'
                + fn.vector_read(ins, ops[1], 'vb', 16)
                + '{uint32_t m=c->mxcsr;for(unsigned j=0;j<4;++j){a=se_lane(va,j,4);b=se_lane(vb,j,4);'
                  'if(se_fp_scalar(c,SE_FP_SUB32,a,b,&t)){c->mxcsr=m;return c->error;}'
                  'se_setlane(va,j,4,t);}}' + 'memcpy(' + dst + ',va,16);')
    if n in ('addpd', 'subpd', 'mulpd'):
        kind = {'addpd': 'SE_FP_ADD64', 'subpd': 'SE_FP_SUB64', 'mulpd': 'SE_FP_MUL64'}[n]
        if src is None and (ops[1].type != x86.X86_OP_MEM or ops[1].size != 16):
            raise Unsupported(f'{n.upper()} source width unverified')
        return (_align(fn, ins, ops[1]) + f'memcpy(va,{dst},16);'
                + fn.vector_read(ins, ops[1], 'vb', 16)
                + '{uint32_t m=c->mxcsr;for(unsigned j=0;j<2;++j){a=se_lane(va,j,8);b=se_lane(vb,j,8);'
                  'if(se_fp_scalar(c,' + kind + ',a,b,&t)){c->mxcsr=m;return c->error;}'
                  'se_setlane(va,j,8,t);}}' + 'memcpy(' + dst + ',va,16);')
    if n in ('sqrtps', 'cvttps2dq'):
        kind = 'SE_FP_SQRT32' if n == 'sqrtps' else 'SE_FP_F32_I32_TRUNC'
        if src is None and (ops[1].type != x86.X86_OP_MEM or ops[1].size != 16):
            raise Unsupported(f'{n.upper()} source width unverified')
        return (_align(fn, ins, ops[1]) + fn.vector_read(ins, ops[1], 'va', 16)
                + '{uint32_t m=c->mxcsr;for(unsigned j=0;j<4;++j){a=se_lane(va,j,4);'
                  'if(se_fp_scalar(c,' + kind + ',a,0,&t)){c->mxcsr=m;return c->error;}'
                  'se_setlane(vb,j,4,t);}}' + 'memcpy(' + dst + ',vb,16);')
    return None
