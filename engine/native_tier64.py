#!/usr/bin/env python3
"""Native tier (NT) generator - docs/PLAN-SE64-NATIVE-TIER.md section 4.

One single-entry C function `int nt_<entry>(SeCpu *C)` per original function. Inside, the guest
registers, arithmetic flags, XMM and MXCSR live in a local `SeNt` whose address never escapes, so the
compiler keeps them in machine registers. Guest memory is identity-mapped (guest address == host
address): every access is one host load/store, faults are delivered by the MMU. There is no rip
store, no step counter, no observer, no region/window check and no error polling on the fast path.

Instruction semantics are NOT re-implemented: the text of lift.Function.statement() is re-targeted to
`sn_*` clones of the proven runtime.h helpers (native_tier64.h, derived mechanically like
block_locals64.h). Statements outside the cloned vocabulary run as "slow" statements on the real
SeCpu, bracketed by an exact publish/reload of the touched state.

State protocol (v1, "struct at the boundary", no ABI trust):
  * SeCpu (C) is the home of every guest register. A register is loaded into the local image at entry
    when it is live-in, reloaded after a sync point (call, slow statement) when it is live there, and
    stored back ("published") at every sync point and exit when it may have been written since the
    last sync (forward may-analysis). Publishing counts as a use in the liveness analysis, so a
    published local is always valid on every path.
  * Arithmetic flags are never published at calls/returns (Win64: unspecified across calls). A
    function that reads flags at entry or after a call is ineligible (stays Tier-0).
  * MXCSR is a register with home C->mxcsr (sticky PE is maintained exactly by the FP fast core).
  * Calls: NT->NT callees are called directly (`nt_T(C)`); everything else goes through the existing
    se_call() protocol (dispatch, return prediction, tail trampoline). Any non-zero result bubbles.

Eligibility (else the function stays Tier-0, reason counted): decodable with allow_untranslated off,
no prefix stop, no unresolved control construct, flags not live-in/after calls, no unknown register
class, size bound.

Usage (private output; never commit generated code):
  native_tier64.py --image SkyrimSE.exe --out DIR [--targets FILE|all] [--jumps local-indirect.json]
  native_tier64.py --write-header       (re)writes tools/se64/native_tier64.h from runtime.h
  native_tier64.py --check-header       exit 1 if native_tier64.h is stale
"""
from __future__ import annotations
import argparse, bisect, hashlib, json, os, re, sys
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

# ----------------------------------------------------------------------------------------------
# Header (helper clones)
# ----------------------------------------------------------------------------------------------
# Helpers cloned verbatim from runtime.h with `SeCpu *c` -> `SeNt *c` and se_ -> sn_. They touch only
# fields SeNt mirrors (r, flags, defined_flags, xmm, mxcsr, error, steps, step_limit) and call each other.
CLONE_RUNTIME = ('se_reg', 'se_put', 'se_add', 'se_sub', 'se_carry', 'se_logic', 'se_incdec', 'se_shift',
                 'se_rotate', 'se_cond', 'se_imul', 'se_div', 'se_idiv', 'se_mul32', 'se_mul64', 'se_imul1',
                 'se_bsr', 'se_bsf', 'se_pause', 'se_fence', 'se_rep_stos16', 'se_rep_stos32', 'se_rep_stos64')
# Exact FP helpers cloned as sn_<name>_x: the slow path of the native FP forms (non-default MXCSR mode).
CLONE_EXACT = ('se_fp_compare', 'se_minmaxss', 'se_divss')
# Pure helpers without SeCpu, cloned always-inline as sn_<name>.
CLONE_PURE = ('se_mask', 'se_sext', 'se_szp')
# Hand-written in the header (identity memory, atomics, native FP with exact fallback, lanes).
HAND = ('se_load', 'se_store', 'se_vload', 'se_vstore', 'se_atomic', 'se_atomic_delta32', 'se_fp_scalar',
        'se_fp_compare', 'se_ucomiss', 'se_comiss', 'se_ucomisd', 'se_comisd', 'se_minmaxss', 'se_divss',
        'se_lane', 'se_setlane')
SN_NAMES = set(CLONE_RUNTIME) | set(HAND) | set(CLONE_PURE)
PURE = set()
TOKENS = {'memcpy', 'memset', 'sn_vlogic', 'UINT64_C', 'UINT32_C', 'INT64_C', 'INT32_C', '__builtin_bswap32',
          '__builtin_bswap64', '__builtin_clzll', '__builtin_ctzll', '__builtin_popcountll',
          '__builtin_popcount', 'sizeof'}
KEYWORDS = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'do'}
FP_HELPERS = {'se_fp_scalar', 'se_fp_compare', 'se_ucomiss', 'se_comiss', 'se_ucomisd', 'se_comisd',
              'se_minmaxss', 'se_divss'}
# Implicit GPR effects of helpers (reads, writes); writes are treated read-modify-write (never kills).
HELPER_REGS = {'se_mul32': ({0}, {0, 2}), 'se_mul64': ({0}, {0, 2}), 'se_imul1': ({0}, {0, 2}),
               'se_div': ({0, 2}, {0, 2}), 'se_idiv': ({0, 2}, {0, 2}),
               'se_rep_stos16': ({0, 1, 7}, {1, 7}), 'se_rep_stos32': ({0, 1, 7}, {1, 7}),
               'se_rep_stos64': ({0, 1, 7}, {1, 7})}

# REP byte string statements (lift_ext_simdint: `rep movsb` F3 A4 / `rep stosb` F3 AA).
# Their lifted loop reads ONLY the direction flag (c->flags & 0x400, SE_TRAP on DF=1);
# the x86 instructions read no arithmetic flag (SDM MOVS/STOS: flags unaffected). The
# wider forms lift through the se_rep_movs64/se_rep_stos* helpers, whose text never
# mentions c->flags and whose HELPER_REGS model already reads no flag - only these two
# byte-form statements hit the generic `'c->flags' in text -> ALLFLAGS` rule.
REP_STRING_MOVS = frozenset(('rep movsb', 'rep stosb'))


def _extract(text, name, ctype='SeCpu'):
    if ctype is None:
        m = re.search(r'static inline [^\n{;]*\b' + name + r'\([^\n{;]*\{', text)
    else:
        m = re.search(r'static inline [^\n{;]*\b' + name + r'\(\s*' + ctype + r'\s*\*\s*c\b[^\n{;]*\{', text)
    if not m:
        raise ValueError('helper not found: ' + name)
    depth, i = 0, m.end() - 1
    while True:
        ch = text[i]
        depth += ch == '{'
        depth -= ch == '}'
        i += 1
        if depth == 0:
            return text[m.start():i]


def _rename_all(text, mapping):
    names = sorted(mapping, key=len, reverse=True)
    return re.sub(r'\b(' + '|'.join(names) + r')\(', lambda m: mapping[m.group(1)] + '(', text)


PRELUDE = r'''/* Derived from runtime.h by native_tier64.py --write-header; do not edit.
 * Native tier (NT) helpers operating on the local SeNt image (docs/PLAN-SE64-NATIVE-TIER.md 4.2-4.9).
 * Integer/flag helpers are verbatim clones of the proven runtime helpers. Memory is identity-mapped:
 * guest address == host address. Scalar FP uses native IEEE operations in the default MXCSR mode
 * (all exceptions masked, round-to-nearest, no DAZ/FTZ) and the exact SoftFloat path otherwise and
 * for NaN results; MXCSR sticky status bits are NOT maintained by NT code (plan 4.8). */
#ifndef SE64_NATIVE_TIER64_H
#define SE64_NATIVE_TIER64_H
#include "runtime.h"
#include <stdint.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Local guest image. Never pass its address to a non-inlined function. */
typedef struct SeNt {
    uint64_t r[16];
    uint64_t rip, flags, defined_flags;
    uint8_t xmm[16][16];
    int error;
    uint32_t mxcsr;
    uint64_t gs_base, steps, step_limit;
    SeCpu *C;
} SeNt;
#define SN_INLINE static inline __attribute__((always_inline))
/* Scalar guest accesses: relaxed atomics = plain LDR/STR on AArch64 and MOV on x86-64, but never merged
 * or hoisted out of a loop by the compiler (spin loops on memory written by other threads stay live).
 * Misaligned addresses stay legal (AArch64 normal memory / x86). */
SN_INLINE uint64_t sn_load(SeNt *c,uint64_t a,unsigned n){(void)c;
    switch(n){
    case 1:return __atomic_load_n((const uint8_t*)(uintptr_t)a,__ATOMIC_RELAXED);
    case 2:{uint16_t v;__atomic_load((const uint16_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}
    case 4:{uint32_t v;__atomic_load((const uint32_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}
    default:{uint64_t v;__atomic_load((const uint64_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}}
}
SN_INLINE void sn_store(SeNt *c,uint64_t a,uint64_t v,unsigned n){(void)c;
    switch(n){
    case 1:__atomic_store_n((uint8_t*)(uintptr_t)a,(uint8_t)v,__ATOMIC_RELAXED);break;
    case 2:{uint16_t x=(uint16_t)v;__atomic_store((uint16_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);break;}
    case 4:{uint32_t x=(uint32_t)v;__atomic_store((uint32_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);break;}
    default:__atomic_store((uint64_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);break;}
}
SN_INLINE void sn_vload(SeNt *c,uint64_t a,uint8_t *v,unsigned n){(void)c;memset(v,0,16);memcpy(v,(const void*)(uintptr_t)a,n);}
SN_INLINE void sn_vstore(SeNt *c,uint64_t a,const uint8_t *v,unsigned n){(void)c;memcpy((void*)(uintptr_t)a,v,n);}
/* Little-endian lane access (same values as se_lane/se_setlane on every LE host). */
SN_INLINE uint64_t sn_lane(const uint8_t *v,unsigned lane,unsigned bytes){
    switch(bytes){case 1:return v[lane];case 2:{uint16_t x;memcpy(&x,v+lane*2,2);return x;}
    case 4:{uint32_t x;memcpy(&x,v+lane*4,4);return x;}default:{uint64_t x;memcpy(&x,v+lane*8,8);return x;}}
}
SN_INLINE void sn_setlane(uint8_t *v,unsigned lane,unsigned bytes,uint64_t x){
    switch(bytes){case 1:v[lane]=(uint8_t)x;break;case 2:{uint16_t y=(uint16_t)x;memcpy(v+lane*2,&y,2);break;}
    case 4:{uint32_t y=(uint32_t)x;memcpy(v+lane*4,&y,4);break;}default:memcpy(v+lane*8,&x,8);break;}
}
/* Packed logic (XORPS/ANDPS/ORPS/ANDNPS/PXOR/PAND/POR/PANDN): same bytes as lift.py's byte loop, as two
 * 64-bit operations so the register image is never split into bytes. */
SN_INLINE void sn_vlogic(uint8_t *d,const uint8_t *s,int negate,int op){
    uint64_t a0,a1,b0,b1;memcpy(&a0,d,8);memcpy(&a1,d+8,8);memcpy(&b0,s,8);memcpy(&b1,s+8,8);
    if(negate){a0=~a0;a1=~a1;}
    if(op=='^'){a0^=b0;a1^=b1;}else if(op=='&'){a0&=b0;a1&=b1;}else{a0|=b0;a1|=b1;}
    memcpy(d,&a0,8);memcpy(d+8,&a1,8);
}
/* LOCK RMW: same contract as se_atomic (aligned only; misaligned = explicit SE_ALIGNMENT stop). */
SN_INLINE uint64_t sn_atomic(SeNt *c,uint64_t addr,uint64_t expected,uint64_t value,unsigned n,int exchange){
    if(addr&(n-1)){c->error=SE_ALIGNMENT;return 0;}
    void*p=(void*)(uintptr_t)addr;
#define SN_ATOMIC_CASE(N,T) case N: { T old=(T)expected; \
    if(exchange)old=__atomic_exchange_n((T *)p,(T)value,__ATOMIC_SEQ_CST); \
    else __atomic_compare_exchange_n((T *)p,&old,(T)value,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST); \
    return old; }
    switch(n){SN_ATOMIC_CASE(1,uint8_t) SN_ATOMIC_CASE(2,uint16_t) SN_ATOMIC_CASE(4,uint32_t) SN_ATOMIC_CASE(8,uint64_t)}
#undef SN_ATOMIC_CASE
    c->error=SE_MEMORY;return 0;
}
SN_INLINE uint64_t sn_atomic_delta32(SeNt *c,uint64_t address,uint32_t delta){
    if(address&3){c->error=SE_ALIGNMENT;return 0;}
    return __atomic_fetch_add((uint32_t*)(uintptr_t)address,delta,__ATOMIC_SEQ_CST);
}
'''

FP_GLUE = r'''#if defined(__clang__)
#define SN_FP_PRAGMA _Pragma("clang fp contract(off)")
#else
#define SN_FP_PRAGMA
#endif
SN_INLINE float sn_f32(uint64_t x){uint32_t y=(uint32_t)x;float f;memcpy(&f,&y,4);return f;}
SN_INLINE uint64_t sn_u32(float f){uint32_t x;memcpy(&x,&f,4);return x;}
SN_INLINE double sn_f64(uint64_t x){double f;memcpy(&f,&x,8);return f;}
SN_INLINE uint64_t sn_u64(double f){uint64_t x;memcpy(&x,&f,8);return x;}
/* Default mode: reserved bits clear, all six exceptions masked, RN, DAZ=FTZ=0 (sticky bits ignored). */
SN_INLINE int sn_fp_mode_ok(const SeNt *c){return (c->mxcsr&UINT32_C(0xffffffc0))==UINT32_C(0x1f80);}
/* Exact slow path: SoftFloat on the real SeCpu with the NT mode; sticky changes are discarded. Values
 * in, values out: the address of the local SeNt image must never escape. */
typedef struct { uint64_t out; int rc; } SnFpSlow64;
__attribute__((noinline,cold)) static SnFpSlow64 sn_fp_scalar_slow(SeCpu *C,unsigned op,uint64_t a,uint64_t b,uint32_t mxcsr){
    SnFpSlow64 r={0,0};uint32_t saved=C->mxcsr;int saved_error=C->error;C->mxcsr=mxcsr;C->error=0;
    r.rc=se_fp_scalar(C,op,a,b,&r.out);C->error=saved_error;C->mxcsr=saved;return r;
}
SN_INLINE int sn_fp_scalar(SeNt *c,unsigned op,uint64_t a,uint64_t b,uint64_t *out){
SN_FP_PRAGMA
    if(__builtin_expect(c->error,0))return c->error;
    if(__builtin_expect(sn_fp_mode_ok(c),1)){
        uint64_t r=0;int slow=0;
        switch(op){
        case SE_FP_ADD32:{float x=sn_f32(a)+sn_f32(b);r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_SUB32:{float x=sn_f32(a)-sn_f32(b);r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_MUL32:{float x=sn_f32(a)*sn_f32(b);r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_DIV32:{float x=sn_f32(a)/sn_f32(b);r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_SQRT32:{float x=__builtin_sqrtf(sn_f32(a));r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_ADD64:{double x=sn_f64(a)+sn_f64(b);r=sn_u64(x);slow=x!=x;break;}
        case SE_FP_SUB64:{double x=sn_f64(a)-sn_f64(b);r=sn_u64(x);slow=x!=x;break;}
        case SE_FP_MUL64:{double x=sn_f64(a)*sn_f64(b);r=sn_u64(x);slow=x!=x;break;}
        case SE_FP_DIV64:{double x=sn_f64(a)/sn_f64(b);r=sn_u64(x);slow=x!=x;break;}
        case SE_FP_F32_F64:{float x=sn_f32(a);slow=x!=x;r=sn_u64((double)x);break;}
        case SE_FP_F64_F32:{double x=sn_f64(a);slow=x!=x;r=sn_u32((float)x);break;}
        case SE_FP_I32_F32:{int32_t i=(int32_t)(uint32_t)a;r=sn_u32((float)i);break;}
        case SE_FP_I64_F32:{int64_t i;memcpy(&i,&a,8);r=sn_u32((float)i);break;}
        case SE_FP_I64_F64:{int64_t i;memcpy(&i,&a,8);r=sn_u64((double)i);break;}
        /* x86 integer indefinite for NaN/out of range (comparisons with NaN are false). */
        case SE_FP_F32_I32_TRUNC:{float x=sn_f32(a);r=(x>-2147483904.0f&&x<2147483648.0f)?(uint32_t)(int32_t)x:UINT32_C(0x80000000);break;}
        case SE_FP_F32_I32_ROUND:{float x=__builtin_rintf(sn_f32(a));r=(x>=-2147483648.0f&&x<2147483648.0f)?(uint32_t)(int32_t)x:UINT32_C(0x80000000);break;}
        case SE_FP_F32_I64_TRUNC:{float x=sn_f32(a);r=(x>-9223373136366403584.0f&&x<9223372036854775808.0f)?(uint64_t)(int64_t)x:UINT64_C(0x8000000000000000);break;}
        case SE_FP_F64_I32_TRUNC:{double x=sn_f64(a);r=(x>-2147483649.0&&x<2147483648.0)?(uint32_t)(int32_t)x:UINT32_C(0x80000000);break;}
        case SE_FP_F64_I64_TRUNC:{double x=sn_f64(a);r=(x>-9223372036854777856.0&&x<9223372036854775808.0)?(uint64_t)(int64_t)x:UINT64_C(0x8000000000000000);break;}
        default:slow=1;break;
        }
        if(__builtin_expect(!slow,1)){*out=r;return SE_OK;}
    }
    SnFpSlow64 s=sn_fp_scalar_slow(c->C,op,a,b,c->mxcsr);
    if(s.rc){c->error=s.rc;return s.rc;}*out=s.out;return SE_OK;
}
'''

FP_NATIVE2 = r'''/* Cold exact paths on a private SeNt (values in/out; the caller's image never escapes). */
typedef struct { int rc; uint64_t flags; } SnCmpSlow64;
typedef struct { int rc; uint32_t out; } SnMinMaxSlow64;
__attribute__((noinline,cold)) static SnCmpSlow64 sn_fp_compare_slow(uint64_t a,uint64_t b,unsigned bits,int signal_qnan,uint32_t mxcsr,uint64_t flags){
    SeNt t;memset(&t,0,sizeof t);t.mxcsr=mxcsr;t.flags=flags;SnCmpSlow64 r;r.rc=sn_fp_compare_x(&t,a,b,bits,signal_qnan);r.flags=t.flags;return r;
}
__attribute__((noinline,cold)) static SnMinMaxSlow64 sn_minmaxss_slow(uint32_t a,uint32_t b,unsigned minimum,uint32_t mxcsr){
    SeNt t;memset(&t,0,sizeof t);t.mxcsr=mxcsr;SnMinMaxSlow64 r={0,0};r.rc=sn_minmaxss_x(&t,a,b,minimum,&r.out);return r;
}
/* COMISS/UCOMISS/COMISD/UCOMISD: ZF|PF|CF unordered, ZF equal (+0==-0), CF less, OF/SF/AF clear. */
SN_INLINE int sn_fp_compare(SeNt *c,uint64_t a,uint64_t b,unsigned bits,int signal_qnan){
    if(__builtin_expect(c->error,0))return c->error;
    if(__builtin_expect(sn_fp_mode_ok(c),1)){
        unsigned f;
        if(bits==32){float x=sn_f32(a),y=sn_f32(b);f=(x!=x||y!=y)?(ZF|PF|CF):x==y?ZF:x<y?CF:0;}
        else{double x=sn_f64(a),y=sn_f64(b);f=(x!=x||y!=y)?(ZF|PF|CF):x==y?ZF:x<y?CF:0;}
        c->flags=(c->flags&~(uint64_t)ARITH)|f;c->defined_flags|=ARITH;return SE_OK;
    }
    SnCmpSlow64 r=sn_fp_compare_slow(a,b,bits,signal_qnan,c->mxcsr,c->flags&~(uint64_t)ARITH);
    if(r.rc){c->error=r.rc;return r.rc;}c->flags=r.flags;c->defined_flags|=ARITH;return SE_OK;
}
SN_INLINE int sn_ucomiss(SeNt*c,uint32_t a,uint32_t b){return sn_fp_compare(c,a,b,32,0);}
SN_INLINE int sn_comiss(SeNt*c,uint32_t a,uint32_t b){return sn_fp_compare(c,a,b,32,1);}
SN_INLINE int sn_ucomisd(SeNt*c,uint64_t a,uint64_t b){return sn_fp_compare(c,a,b,64,0);}
SN_INLINE int sn_comisd(SeNt*c,uint64_t a,uint64_t b){return sn_fp_compare(c,a,b,64,1);}
/* MINSS/MAXSS: first operand only when strictly less/greater, else the second (NaN, +-0). */
SN_INLINE int sn_minmaxss(SeNt*c,uint32_t a,uint32_t b,unsigned minimum,uint32_t*out){
    if(__builtin_expect(c->error,0))return c->error;
    if(__builtin_expect(sn_fp_mode_ok(c),1)){float x=sn_f32(a),y=sn_f32(b);*out=(minimum?x<y:x>y)?a:b;return SE_OK;}
    SnMinMaxSlow64 r=sn_minmaxss_slow(a,b,minimum,c->mxcsr);
    if(r.rc){c->error=r.rc;return r.rc;}*out=r.out;return SE_OK;
}
SN_INLINE int sn_divss(SeNt *c,uint32_t a,uint32_t b,uint32_t *result){
    uint64_t q;int rc=sn_fp_scalar(c,SE_FP_DIV32,a,b,&q);if(rc)return rc;*result=(uint32_t)q;return SE_OK;
}
'''

VFP_GLUE = r'''/* ---- Packed-SSE vector fast path (generator option --vector-fp) ----
 * One NEON/SSE vector operation replaces the per-lane sn_fp_scalar loop of ADDPS/SUBPS/MULPS/
 * DIVPS/SQRTPS/ADDPD/SUBPD/MULPD/CVTDQ2PS/CVTPS2DQ/CVTTPS2DQ/CVTPD2PS/CVTPS2PD when the exact
 * commit conditions of today's per-lane fast path hold for ALL lanes, checked with ONE vector
 * compare; otherwise the helper returns 0 and the caller runs today's lane-wise code unchanged.
 *  * mode: sn_fp_ok = no pending error + default MXCSR (all masked, RN, DAZ/FTZ clear), the same
 *    condition sn_fp_scalar checks per lane;
 *  * NaN: the lane-wise path goes to the exact SoftFloat path whenever a lane's RESULT is NaN
 *    (payload/quieting are implementation choices on AArch64); the vector path therefore commits
 *    only when no result lane is NaN (r==r on all lanes). Conversions that can consume a NaN are
 *    guarded on the INPUT range instead, with the exact constants of the lane-wise path, because
 *    AArch64 FCVT* saturates where x86 delivers the integer indefinite.
 *  * rounding: add/sub/mul/div/sqrt are correctly rounded by both ISAs in binary32/64, and this
 *    code is compiled with fp contraction off (SN_FP_PRAGMA) and the host FP environment left at
 *    its process default (FPCR.FZ=0 / MXCSR DAZ+FTZ clear: the port never writes either), so
 *    overflow, underflow, denormals and signed zeros are bit-identical whenever no NaN appears.
 * Helper contract: returns 1 = result committed into the destination buffer, 0 = fall through. */
#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#endif
typedef float sn_v4sf __attribute__((__vector_size__(16)));
typedef double sn_v2sd __attribute__((__vector_size__(16)));
typedef int32_t sn_v4si __attribute__((__vector_size__(16)));
typedef int64_t sn_v2sl __attribute__((__vector_size__(16)));
static const sn_v4sf sn_vfp_i32_min={-2147483648.0f,-2147483648.0f,-2147483648.0f,-2147483648.0f};
static const sn_v4sf sn_vfp_i32_lim={2147483648.0f,2147483648.0f,2147483648.0f,2147483648.0f};
static const sn_v4sf sn_vfp_tr_lo={-2147483904.0f,-2147483904.0f,-2147483904.0f,-2147483904.0f};
/* Vector compare masks are all-ones/all-zeros per lane; "all lanes true" = AND of the words. */
SN_INLINE int sn_vfp_all4(sn_v4si m){int32_t x[4];memcpy(x,&m,16);return (x[0]&x[1]&x[2]&x[3])==(int32_t)~0u;}
SN_INLINE int sn_vfp_all2(sn_v2sl m){int64_t x[2];memcpy(x,&m,16);return (x[0]&x[1])==(int64_t)-1;}
SN_INLINE int sn_vfp_ok(const SeNt *c){return !__builtin_expect(c->error,0)&&__builtin_expect(sn_fp_mode_ok(c),1);}
/* ADDPS/SUBPS/MULPS/DIVPS: destination = va (in place). */
#define SN_VFP_BIN32(FN,OP) SN_INLINE int FN(SeNt *c,uint8_t *va,const uint8_t *vb){SN_FP_PRAGMA \
    if(!sn_vfp_ok(c))return 0; \
    sn_v4sf x,y,r;memcpy(&x,va,16);memcpy(&y,vb,16);r=x OP y; \
    if(__builtin_expect(!sn_vfp_all4(r==r),0))return 0; \
    memcpy(va,&r,16);return 1;}
/* ADDPD/SUBPD/MULPD: destination = va (in place). */
#define SN_VFP_BIN64(FN,OP) SN_INLINE int FN(SeNt *c,uint8_t *va,const uint8_t *vb){SN_FP_PRAGMA \
    if(!sn_vfp_ok(c))return 0; \
    sn_v2sd x,y,r;memcpy(&x,va,16);memcpy(&y,vb,16);r=x OP y; \
    if(__builtin_expect(!sn_vfp_all2(r==r),0))return 0; \
    memcpy(va,&r,16);return 1;}
SN_VFP_BIN32(sn_vfp_add32,+)
SN_VFP_BIN32(sn_vfp_sub32,-)
SN_VFP_BIN32(sn_vfp_mul32,*)
SN_VFP_BIN32(sn_vfp_div32,/)
SN_VFP_BIN64(sn_vfp_add64,+)
SN_VFP_BIN64(sn_vfp_sub64,-)
SN_VFP_BIN64(sn_vfp_mul64,*)
/* SQRTPS: destination = vb. */
SN_INLINE int sn_vfp_sqrt32(SeNt *c,const uint8_t *va,uint8_t *vb){SN_FP_PRAGMA
    if(!sn_vfp_ok(c))return 0;
    sn_v4sf x,r;memcpy(&x,va,16);
#if defined(__clang__) && __has_builtin(__builtin_elementwise_sqrt)
    r=__builtin_elementwise_sqrt(x);
#elif defined(__x86_64__) || defined(_M_X64)
    {__m128 v,w;memcpy(&v,&x,16);w=_mm_sqrt_ps(v);memcpy(&r,&w,16);}
#else
    {float a[4];memcpy(a,&x,16);for(unsigned i=0;i<4;++i)a[i]=__builtin_sqrtf(a[i]);memcpy(&r,a,16);}
#endif
    if(__builtin_expect(!sn_vfp_all4(r==r),0))return 0;
    memcpy(vb,&r,16);return 1;}
/* CVTDQ2PS: int32->binary32 round-to-nearest, never NaN, never slow in the default mode. */
SN_INLINE int sn_vfp_i32f32(SeNt *c,const uint8_t *va,uint8_t *vb){SN_FP_PRAGMA
    if(!sn_vfp_ok(c))return 0;
    sn_v4si x;sn_v4sf r;memcpy(&x,va,16);
#if defined(__aarch64__)
    {int32x4_t v;float32x4_t w;memcpy(&v,&x,16);w=vcvtq_f32_s32(v);memcpy(&r,&w,16);}
#elif defined(__x86_64__) || defined(_M_X64)
    {__m128i v;__m128 w;memcpy(&v,&x,16);w=_mm_cvtepi32_ps(v);memcpy(&r,&w,16);}
#else
    {int32_t a[4];float b[4];memcpy(a,&x,16);for(unsigned i=0;i<4;++i)b[i]=(float)a[i];memcpy(&r,b,16);}
#endif
    memcpy(vb,&r,16);return 1;}
/* CVTPS2DQ (round-to-nearest): commit only lanes whose x86 range test holds. Every binary32 in
 * [-2^31,2^31) has its nearest-even integer in int32 range (the float below 2^31 is 2^31-128),
 * so the raw-input test with the lane-wise constants is equivalent to testing rint(x); NaN fails. */
SN_INLINE int sn_vfp_f32i32rn(SeNt *c,const uint8_t *va,uint8_t *vb){SN_FP_PRAGMA
    if(!sn_vfp_ok(c))return 0;
    sn_v4sf x;sn_v4si r;memcpy(&x,va,16);
    sn_v4si ok=(x>=sn_vfp_i32_min)&(x<sn_vfp_i32_lim);
    if(__builtin_expect(!sn_vfp_all4(ok),0))return 0;
#if defined(__aarch64__)
    {float32x4_t v;int32x4_t w;memcpy(&v,&x,16);w=vcvtnq_s32_f32(v);memcpy(&r,&w,16);}
#elif defined(__x86_64__) || defined(_M_X64)
    {__m128 v;__m128i w;memcpy(&v,&x,16);w=_mm_cvtps_epi32(v);memcpy(&r,&w,16);}
#else
    {float a[4];int32_t b[4];memcpy(a,&x,16);for(unsigned i=0;i<4;++i)b[i]=(int32_t)__builtin_rintf(a[i]);memcpy(&r,b,16);}
#endif
    memcpy(vb,&r,16);return 1;}
/* CVTTPS2DQ (truncate): the exact lane-wise bounds (a float above -2147483904.0f is >= -2^31). */
SN_INLINE int sn_vfp_f32i32tr(SeNt *c,const uint8_t *va,uint8_t *vb){SN_FP_PRAGMA
    if(!sn_vfp_ok(c))return 0;
    sn_v4sf x;sn_v4si r;memcpy(&x,va,16);
    sn_v4si ok=(x>sn_vfp_tr_lo)&(x<sn_vfp_i32_lim);
    if(__builtin_expect(!sn_vfp_all4(ok),0))return 0;
#if defined(__aarch64__)
    {float32x4_t v;int32x4_t w;memcpy(&v,&x,16);w=vcvtq_s32_f32(v);memcpy(&r,&w,16);}
#elif defined(__x86_64__) || defined(_M_X64)
    {__m128 v;__m128i w;memcpy(&v,&x,16);w=_mm_cvttps_epi32(v);memcpy(&r,&w,16);}
#else
    {float a[4];int32_t b[4];memcpy(a,&x,16);for(unsigned i=0;i<4;++i)b[i]=(int32_t)a[i];memcpy(&r,b,16);}
#endif
    memcpy(vb,&r,16);return 1;}
/* CVTPD2PS: two binary64 -> lanes 0,1 (the caller pre-zeroed vb; NaN lanes -> fall through). */
SN_INLINE int sn_vfp_f64f32(SeNt *c,const uint8_t *va,uint8_t *vb){SN_FP_PRAGMA
    if(!sn_vfp_ok(c))return 0;
    sn_v2sd x;sn_v4sf r;memcpy(&x,va,16);
#if defined(__aarch64__)
    {float64x2_t v;float32x2_t w;float32x4_t q;memcpy(&v,&x,16);w=vcvt_f32_f64(v);
     q=vcombine_f32(w,vdup_n_f32(0.0f));memcpy(&r,&q,16);}
#elif defined(__x86_64__) || defined(_M_X64)
    {__m128d v;__m128 w;memcpy(&v,&x,16);w=_mm_cvtpd_ps(v);memcpy(&r,&w,16);}
#else
    {double a[2];float b[4]={0,0,0,0};memcpy(a,&x,16);b[0]=(float)a[0];b[1]=(float)a[1];memcpy(&r,b,16);}
#endif
    if(__builtin_expect(!sn_vfp_all4(r==r),0))return 0;
    memcpy(vb,&r,16);return 1;}
/* CVTPS2PD: lanes 0,1 -> two binary64 (widening is exact; NaN input -> NaN result -> fall through). */
SN_INLINE int sn_vfp_f32f64(SeNt *c,const uint8_t *va,uint8_t *vb){SN_FP_PRAGMA
    if(!sn_vfp_ok(c))return 0;
    sn_v4sf x;sn_v2sd r;memcpy(&x,va,16);
#if defined(__aarch64__)
    {float32x4_t v;float64x2_t w;memcpy(&v,&x,16);w=vcvt_f64_f32(vget_low_f32(v));memcpy(&r,&w,16);}
#elif defined(__x86_64__) || defined(_M_X64)
    {__m128 v;__m128d w;memcpy(&v,&x,16);w=_mm_cvtps_pd(v);memcpy(&r,&w,16);}
#else
    {float a[4];double b[2];memcpy(a,&x,16);b[0]=(double)a[0];b[1]=(double)a[1];memcpy(&r,b,16);}
#endif
    if(__builtin_expect(!sn_vfp_all2(r==r),0))return 0;
    memcpy(vb,&r,16);return 1;}
'''

VINT_GLUE = r'''/* ---- Packed-SSE integer/permute/compare fast paths (generator option --vector-int) ----
 * Three exact families, all INTEGER semantics (bit-exact by construction, no FP environment
 * involvement, no commit conditions - the helper always returns 1 after writing dst):
 *  * sn_vperm: constant byte permutation of two 16-byte sources. Indices 0..15 select a[i],
 *    16..31 select b[i-16], >=32 write zero. Partial writes whose untouched bytes must keep
 *    the destination are emitted with a = the destination register itself (the helper reads
 *    its sources fully before storing), so every constant permute the lifter emits today
 *    (shufps/pshufd/unpck(l/h)ps/movlhps/movhlps/psrldq/pslldq/pshuflw/pshufhw/palignr/...) maps to
 *    one table-vector op on AArch64 (vqtbl2q: an out-of-range index delivers 0, exactly the
 *    >=32 rule).
 *  * sn_vint: lane-wise integer add/sub/mul-lo/eq/gt-signed/sll/srl/sra at lane width
 *    8/16/32/64 bits, as UNSIGNED vector arithmetic (two's-complement wraparound = x86; the
 *    lane-wise code it replaces relies on the same wrap through truncating sn_setlane).
 *    Shift counts are generator-checked 0 <= imm < width; an out-of-range count or unknown
 *    shape returns 0 and the original lane-wise statement runs.
 *  * sn_vmsk: MOVMSKPS/MOVMSKPD sign-bit extraction, pure integer.
 * Plus two FP fast paths that replace whole slow statements (publish -> helper -> reload):
 *  * sn_vfp_minmax: MINPS/MAXPS register form. x86 returns src2 on equal operands and on
 *    +-0 pairs, and the plain select (x<y?x:y / x>y?x:y) does exactly that; NaN inputs,
 *    denormal inputs and any non-default MXCSR decline (those must take the exact SDM
 *    helper, which also charges the IE/DE sticky bits of the NT FP contract).
 *  * sn_vfp_cmpps: CMPPS/CMPSS register form. With no NaN and no denormal inputs in the
 *    default mode every predicate is a plain vector compare (unord -> 0, ord -> all ones);
 *    lanes==1 writes lane 0 only. Same decline domain as sn_vfp_minmax. */
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
typedef uint8_t sn_u8v __attribute__((__vector_size__(16)));
typedef uint16_t sn_u16v __attribute__((__vector_size__(16)));
typedef uint32_t sn_u32v __attribute__((__vector_size__(16)));
typedef uint64_t sn_u64v __attribute__((__vector_size__(16)));
typedef int8_t sn_s8v __attribute__((__vector_size__(16)));
typedef int16_t sn_s16v __attribute__((__vector_size__(16)));
typedef int32_t sn_s32v __attribute__((__vector_size__(16)));
typedef int64_t sn_s64v __attribute__((__vector_size__(16)));
typedef float sn_f32x4 __attribute__((__vector_size__(16)));
typedef int32_t sn_i32x4 __attribute__((__vector_size__(16)));
SN_INLINE int sn_vi_all4(sn_i32x4 m){int32_t x[4];memcpy(x,&m,16);return (x[0]&x[1]&x[2]&x[3])==(int32_t)~0u;}
SN_INLINE int sn_vperm(uint8_t *dst,const uint8_t *a,const uint8_t *b,const unsigned char *idx){
#if defined(__aarch64__)
    uint8x16_t xa,xb,iv,xr;memcpy(&xa,a,16);memcpy(&xb,b,16);memcpy(&iv,idx,16);
    {uint8x16x2_t t;t.val[0]=xa;t.val[1]=xb;xr=vqtbl2q_u8(t,iv);}
    memcpy(dst,&xr,16);
#else
    /* portable, no intrinsics: the HOST x86 candidate build must not need -mssse3
     * (it would change codegen of the whole library vs the baseline candidate and
     * pollute the A/B replay comparison; the ARM side is the only perf consumer) */
    uint8_t r[16];
    for(unsigned j=0;j<16;++j){unsigned char i=idx[j];r[j]=i<16?a[i]:i<32?b[i-16]:0;}
    memcpy(dst,r,16);
#endif
    return 1;}
/* op: '+' '-' '*' 'e'(eq) 'g'(gt, signed) 'L'(sll) 'R'(srl) 'A'(sra, signed); w = lane bits */
#define SN_VINT_W(W,UT,ST) \
    if(w==W){sn_u##UT##v x,y,r;memcpy(&x,pa,16);memcpy(&y,pb,16); \
        if(op=='+')r=x+y;else if(op=='-')r=x-y;else if(op=='*')r=x*y; \
        else if(op=='e')r=(sn_u##UT##v)(x==y); \
        else if(op=='g'){sn_s##ST##v sx,sy;memcpy(&sx,&x,16);memcpy(&sy,&y,16);r=(sn_u##UT##v)(sx>sy);} \
        else if(op=='L'){if((unsigned long)imm>=(W))return 0;r=x<<imm;} \
        else if(op=='R'){if((unsigned long)imm>=(W))return 0;r=x>>imm;} \
        else if(op=='A'){if((unsigned long)imm>=(W))return 0;{sn_s##ST##v sx;memcpy(&sx,&x,16);sx=sx>>imm;r=(sn_u##UT##v)sx;}} \
        else return 0;memcpy(dst,&r,16);return 1;}
SN_INLINE int sn_vint(uint8_t *dst,const uint8_t *pa,const uint8_t *pb,int op,int w,long imm){
    SN_VINT_W(8,8,8)
    SN_VINT_W(16,16,16)
    SN_VINT_W(32,32,32)
    SN_VINT_W(64,64,64)
    return 0;}
SN_INLINE uint64_t sn_vmsk(const uint8_t *p,int w){
    /* sign bits of the top 2 (pd) or 4 (ps) lanes; a handful of scalar ops on every host */
    if(w==8){uint64_t x[2];memcpy(x,p,16);return ((x[0]>>63)<<0)|((x[1]>>63)<<1);}
    {uint32_t x[4];memcpy(x,p,16);
     return ((x[0]>>31)<<0)|((x[1]>>31)<<1)|((x[2]>>31)<<2)|((x[3]>>31)<<3);}
}
/* 1 = both operands are NaN-free and zero-or-normal in every lane (the fast domain). */
SN_INLINE int sn_vi_dom(const uint8_t *pa,const uint8_t *pb){
    sn_f32x4 x,y;sn_i32x4 xi,yi,z;
    memcpy(&x,pa,16);memcpy(&y,pb,16);
    if(__builtin_expect(!sn_vi_all4((sn_i32x4)(x==x)),0))return 0;
    if(__builtin_expect(!sn_vi_all4((sn_i32x4)(y==y)),0))return 0;
    memcpy(&xi,&x,16);memcpy(&yi,&y,16);
    {const sn_i32x4 m={0x7fffffff,0x7fffffff,0x7fffffff,0x7fffffff};
     const sn_i32x4 dn={0x00800000,0x00800000,0x00800000,0x00800000};
     const sn_i32x4 zz={0,0,0,0};
     xi&=m;yi&=m;z=((xi==zz)|(xi>=dn))&((yi==zz)|(yi>=dn));}
    return sn_vi_all4(z);}
SN_INLINE int sn_vmskpd(SeNt *c,int u,const uint8_t *p){
    sn_put(c,u,32,0,sn_vmsk(p,8));return 1;}
SN_INLINE int sn_vfp_minmax(SeNt *c,uint8_t *dst,const uint8_t *pb,int ismin){
    if(__builtin_expect(c->error||!sn_fp_mode_ok(c),0))return 0;
    if(__builtin_expect(!sn_vi_dom(dst,pb),0))return 0;
    sn_f32x4 x,y;memcpy(&x,dst,16);memcpy(&y,pb,16);
    sn_i32x4 m,xi,yi,r;memcpy(&xi,&x,16);memcpy(&yi,&y,16);
    m=ismin?(x<y):(x>y);   /* x86 min/max returns src2 on equal and on +-0: plain select */
    r=(m&xi)|(~m&yi);
    memcpy(dst,&r,16);return 1;}
SN_INLINE int sn_vfp_cmpps(SeNt *c,uint8_t *dst,const uint8_t *pb,int pred,int lanes){
    if(__builtin_expect(c->error||!sn_fp_mode_ok(c),0))return 0;
    if(__builtin_expect(!sn_vi_dom(dst,pb),0))return 0;
    sn_f32x4 x,y;sn_i32x4 r;
    memcpy(&x,dst,16);memcpy(&y,pb,16);
    switch(pred){
    case 0:r=(sn_i32x4)(x==y);break;
    case 1:r=(sn_i32x4)(x<y);break;
    case 2:r=(sn_i32x4)(x<=y);break;
    case 3:r=(sn_i32x4){0,0,0,0};break;   /* unord: no NaN in the domain */
    case 4:r=~(sn_i32x4)(x==y);break;
    case 5:r=~(sn_i32x4)(x<y);break;
    case 6:r=~(sn_i32x4)(x<=y);break;
    default:r=(sn_i32x4){-1,-1,-1,-1};break; /* ord */
    }
    if(lanes==1){uint8_t o[16];memcpy(o,dst,16);memcpy(o,&r,4);memcpy(dst,o,16);}
    else memcpy(dst,&r,16);
    return 1;}
'''


EPILOGUE = r'''/* ---- NT runtime glue (shared by every generated unit; defined in native_tier_rt64.c) ---- */
/* Non-local / mismatched return: same semantics as an se_ret prediction miss. */
int nt_bubble64(SeCpu *C,int rc,uint64_t resume);
/* A callee/import/slow statement returned 0 but left C->error set: Tier-0 stops at its next instruction
 * boundary (se_step); NT stops here (logged once per site class). */
int nt_error64(SeCpu *C,uint64_t pc);
/* Tail transfer to a non-NT target: nested dispatch with the activation's return prediction
 * (guest return address at the entry RSP rsp0, RSP after return rsp0+8). */
int nt_tail_dispatch64(SeCpu *C,uint64_t target,uint64_t rsp0);
/* Non-NT calls from NT code: the exact se_call protocol, plus a bounded log of error results and
 * resume mismatches (device arm N2c: a silent SE_TARGET inside an NT call chain). */
int nt_se_call64(SeCpu *C,uint64_t target,uint64_t resume);
/* R21 ntbridge1: bridge-bank direct call-out (opt-in generator flag --bridge-direct). The driver
 * installs ONE entry (se64_nt_set_bridge_call64) at arming, exactly like the import table; a call
 * site whose runtime target lies in a D3D11/DXGI bridge thunk bank asks it to run the call. The
 * entry performs the complete nt_se_call64/nt_tail_dispatch64 protocol with the dispatcher's
 * bridge route semantics (d3dtf gate+route) instead of the generic dispatch chain; anything it
 * does not serve comes back as "not served" and the site takes the unchanged se_call chain.
 * SE_NTBRIDGE_FALLBACK64 is the entry's private "not served" marker: it is not a guest-visible
 * status and never escapes either side. */
#define SE_NTBRIDGE_FALLBACK64 (-2147483647-1)
/* the arming-time handoff target (the driver dlsym's this like the import-table setter); the
 * entry itself is an exported data symbol the generated sites load directly (no wrapper hop) */
/* typedef form on purpose: nt_import_threads64.py's global-declaration scan misread the inline
 * function-pointer declarator as a global named uint64_t (147 import rows lost turn-free, 2026-11-15) */
typedef int (*SeNtBridgeFn64)(SeCpu *, uint64_t, uint64_t, uint64_t);
int se64_nt_set_bridge_call64(SeNtBridgeFn64 fn);
extern SeNtBridgeFn64 volatile se64_nt_bridge_fn64;
/* Bridge thunk banks (d3d11/guest_slots.h): [0x7005000000,0x7006004000) covers the d3d11 bank
 * (0x1000000) plus the CONTIGUOUS dxgi bank (0x4000); [0x700a000000,0x7011000000) is overflow
 * bank 1 (objects 4096..32767) and [0x7030000000,0x7038000000) is overflow bank 2 (32768..65535),
 * cleanly avoiding WinHTTP (0x7012) and SKSE (0x7020). Misaligned or unclassified targets inside
 * these ranges are rejected by the driver entry's own classify (fail closed to the generic chain). */
SN_INLINE int se64_nt_bridge_range64(uint64_t t){
    return (t-UINT64_C(0x7005000000)<UINT64_C(0x1004000))||(t-UINT64_C(0x700a000000)<UINT64_C(0x7000000))||(t-UINT64_C(0x7030000000)<UINT64_C(0x8000000));
}
#define se_call(c_,t_,r_) nt_se_call64((c_),(t_),(r_))
/* Cooperative scheduling at loop back-edges (plan 4.10): NT code has no per-instruction safepoint. The back-edge
 * charges the loop's instruction count to C->steps (approximate step accounting) and enters the existing
 * scheduler safepoint only when the turn deadline passed; no guest state is published (the activation's
 * locals simply stay in this host frame while the thread waits for the turn). */
#include "execution_state64.h"
int nt_poll_slow64(SeCpu *C);
SN_INLINE int nt_poll64(SeCpu *C,unsigned k){
    C->steps+=k;
    const SeExecutionTurn *t=(const SeExecutionTurn*)C->execution_context;
    if(__builtin_expect(t&&(t->parallel||C->steps<t->next_yield)&&C->steps<=C->step_limit,1))return 0;
    return nt_poll_slow64(C);
}
/* Explicit stop at an NT instruction (diagnostic rip; registers of the NT activation are not published). */
__attribute__((cold)) static inline int nt_stop64(SeCpu *C,uint64_t pc,int code){C->rip=pc;C->error=code?code:SE_TARGET;return C->error;}
#if defined(__clang__)
#define NT_MUSTTAIL __attribute__((musttail))
#else
#define NT_MUSTTAIL
#endif
#ifndef NT_FN
#define NT_FN
#endif
#define NT_LIKELY(x) __builtin_expect(!!(x),1)
#define NT_UNLIKELY(x) __builtin_expect(!!(x),0)
/* R21 ntbridge1 site helper: 1 = served (*rc_out = the callee result; the stack/prediction
 * protocol is already finished exactly like se_call's / nt_tail_dispatch64's), 0 = not served
 * (guest state untouched: the site takes the unchanged se_call / nt_tail_dispatch64 chain).
 * Inlined into every --bridge-direct site: one acquire load of the exported entry pointer the
 * driver's arming handoff installed (se64_nt_set_bridge_call64), no wrapper hop. */
SN_INLINE int se64_nt_bridge_try64(SeCpu *C, uint64_t target, uint64_t resume, uint64_t rsp0, int *rc_out) {
    SeNtBridgeFn64 fn = __atomic_load_n(&se64_nt_bridge_fn64, __ATOMIC_ACQUIRE);
    if (NT_UNLIKELY(!fn)) return 0;
    int rc = fn(C, target, resume, rsp0);
    if (rc == SE_NTBRIDGE_FALLBACK64) return 0;
    *rc_out = rc;
    return 1;
}
/* Indirect call targets (plan 4.5): one uint32 per 16 bytes of the NT entry range -> 1 + index of the first
 * entry in that bucket (0 = none); exact address check, a second entry in the same bucket is checked too.
 * Miss = not an NT entry (or a rare 3+ entry bucket) -> the existing se_call/dispatch route. */
typedef int (*SeNtFn64)(SeCpu*);
extern const uint32_t se_nt_bucket64[] __attribute__((visibility("hidden")));
extern const uint64_t se_nt_entry_addr64[] __attribute__((visibility("hidden")));
extern const SeNtFn64 se_nt_entry_fn64[] __attribute__((visibility("hidden")));
extern const uint64_t se_nt_bucket_lo64 __attribute__((visibility("hidden")));
extern const uint64_t se_nt_bucket_count64 __attribute__((visibility("hidden")));
extern const uint32_t se_nt_fn_count64 __attribute__((visibility("hidden")));
SN_INLINE SeNtFn64 nt_lookup_fast64(uint64_t t){
    uint64_t k=(t-se_nt_bucket_lo64)>>4;
    if(NT_UNLIKELY(k>=se_nt_bucket_count64))return 0;
    uint32_t i=se_nt_bucket64[k];
    if(!i)return 0;
    if(se_nt_entry_addr64[i-1]==t)return se_nt_entry_fn64[i-1];
    if(i<se_nt_fn_count64&&se_nt_entry_addr64[i]==t)return se_nt_entry_fn64[i];
    return 0;
}
#ifdef __cplusplus
}
#endif
#endif
'''


# ----------------------------------------------------------------------------------------------
# x86-TSO access mappings for the parallel profile (plan 4.9 / phase 5.3).
# tools/se64/tso/OPTIONS.md is the design document; tools/se64/tso/ holds the device study
# (feature probe, cost kernels, litmus) that decides the mode. LOCK/XCHG (sn_atomic*) are
# seq_cst in every mode and never change here; fences (sn_fence) are already dmb-class.
# ----------------------------------------------------------------------------------------------
TSO_MODES = ('off', 'ldar-stlr', 'ldapr-stlr', 'dmb', 'atomic-acqrel',
             'ldar-stlr-class', 'ldapr-stlr-class', 'ldar-stlr-class-ro', 'ldapr-stlr-class-ro')
_access_re = re.compile(r'/\* Scalar guest accesses.*?(?=/\* Little-endian lane access)', re.S)

# The default (serial-profile) block, kept verbatim for the x86-64 HOST branch of every variant:
_PLAIN_ACCESS = '''SN_INLINE uint64_t sn_load(SeNt *c,uint64_t a,unsigned n){(void)c;
    switch(n){
    case 1:return __atomic_load_n((const uint8_t*)(uintptr_t)a,__ATOMIC_RELAXED);
    case 2:{uint16_t v;__atomic_load((const uint16_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}
    case 4:{uint32_t v;__atomic_load((const uint32_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}
    default:{uint64_t v;__atomic_load((const uint64_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}}
}
SN_INLINE void sn_store(SeNt *c,uint64_t a,uint64_t v,unsigned n){(void)c;
    switch(n){
    case 1:__atomic_store_n((uint8_t*)(uintptr_t)a,(uint8_t)v,__ATOMIC_RELAXED);break;
    case 2:{uint16_t x=(uint16_t)v;__atomic_store((uint16_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);break;}
    case 4:{uint32_t x=(uint32_t)v;__atomic_store((uint32_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);break;}
    default:__atomic_store((uint64_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);break;}
}
SN_INLINE void sn_vload(SeNt *c,uint64_t a,uint8_t *v,unsigned n){(void)c;memset(v,0,16);memcpy(v,(const void*)(uintptr_t)a,n);}
SN_INLINE void sn_vstore(SeNt *c,uint64_t a,const uint8_t *v,unsigned n){(void)c;memcpy((void*)(uintptr_t)a,v,n);}
'''


def _ordered_helpers(ld, st):
    """Instruction emitters for one ordered mapping: ld/st are the load/store mnemonics
    with a %s size suffix slot ('' for the 8/4-register form chosen per width)."""
    return f'''#if defined(__aarch64__)
/* Ordered accessors. NOTE: LDAPR/LDAR/STLR exist only in 32/64-bit forms; byte and
 * halfword accesses use the RCsc LDARB/LDARH/STLRB/STLRH forms (stronger = sound).
 * Every accessor is volatile inline asm: never merged, hoisted or sunk by the compiler. */
SN_INLINE uint8_t  sn_ldo8 (const void*p){{uint8_t  v;__asm__ volatile("ldarb  %w0,[%1]":"=r"(v):"r"(p):"memory");return v;}}
SN_INLINE uint16_t sn_ldo16(const void*p){{uint16_t v;__asm__ volatile("ldarh  %w0,[%1]":"=r"(v):"r"(p):"memory");return v;}}
SN_INLINE uint32_t sn_ldo32(const void*p){{uint32_t v;__asm__ volatile("{ld} %w0,[%1]":"=r"(v):"r"(p):"memory");return v;}}
SN_INLINE uint64_t sn_ldo64(const void*p){{uint64_t v;__asm__ volatile("{ld}  %0,[%1]":"=r"(v):"r"(p):"memory");return v;}}
SN_INLINE uint64_t sn_ldp64(const void*p){{uint64_t v;__asm__ volatile("ldr   %0,[%1]":"=r"(v):"r"(p):"memory");return v;}}
SN_INLINE void sn_stp64(void*p,uint64_t v){{__asm__ volatile("str   %0,[%1]"::"r"(v),"r"(p):"memory");}}
SN_INLINE void sn_sto8 (void*p,uint8_t  v){{__asm__ volatile("stlrb %w0,[%1]"::"r"(v),"r"(p):"memory");}}
SN_INLINE void sn_sto16(void*p,uint16_t v){{__asm__ volatile("stlrh %w0,[%1]"::"r"(v),"r"(p):"memory");}}
SN_INLINE void sn_sto32(void*p,uint32_t v){{__asm__ volatile("{st} %w0,[%1]"::"r"(v),"r"(p):"memory");}}
SN_INLINE void sn_sto64(void*p,uint64_t v){{__asm__ volatile("{st}  %0,[%1]"::"r"(v),"r"(p):"memory");}}
__attribute__((noinline,cold)) static uint64_t sn_ld_cold(uint64_t a,unsigned n){{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint64_t v=0;const uint8_t*p=(const uint8_t*)(uintptr_t)a;
    for(unsigned i=0;i<n;++i)v|=(uint64_t)p[i]<<(8*i);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);return v;
}}
__attribute__((noinline,cold)) static void sn_st_cold(uint64_t a,uint64_t v,unsigned n){{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint8_t*p=(uint8_t*)(uintptr_t)a;for(unsigned i=0;i<n;++i)p[i]=(uint8_t)(v>>(8*i));
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}}
/* 16-byte ordered vector access = two 8-byte halves in x86's non-atomic 16B order:
 * load  : ordered FIRST half (acquire first => x86 LoadLoad between the halves and for
 *         every later access), plain second half;
 * store : plain first half, ordered LAST half (release orders the plain half before it
 *         and everything before any later release). Misaligned => cold path. */
SN_INLINE uint64_t sn_load(SeNt *c,uint64_t a,unsigned n){{(void)c;
    switch(n){{
    case 1:return sn_ldo8((const void*)(uintptr_t)a);
    case 2:if(__builtin_expect((a&1)==0,1))return sn_ldo16((const void*)(uintptr_t)a);break;
    case 4:if(__builtin_expect((a&3)==0,1))return sn_ldo32((const void*)(uintptr_t)a);break;
    default:if(__builtin_expect((a&7)==0,1))return sn_ldo64((const void*)(uintptr_t)a);break;}}
    return sn_ld_cold(a,n);
}}
SN_INLINE void sn_store(SeNt *c,uint64_t a,uint64_t v,unsigned n){{(void)c;
    switch(n){{
    case 1:sn_sto8((void*)(uintptr_t)a,(uint8_t)v);return;
    case 2:if(__builtin_expect((a&1)==0,1)){{sn_sto16((void*)(uintptr_t)a,(uint16_t)v);return;}}break;
    case 4:if(__builtin_expect((a&3)==0,1)){{sn_sto32((void*)(uintptr_t)a,(uint32_t)v);return;}}break;
    default:if(__builtin_expect((a&7)==0,1)){{sn_sto64((void*)(uintptr_t)a,v);return;}}break;}}
    sn_st_cold(a,v,n);
}}
SN_INLINE void sn_vload(SeNt *c,uint64_t a,uint8_t *v,unsigned n){{(void)c;memset(v,0,16);
    if(n<=8){{uint64_t x=sn_load(c,a,n);memcpy(v,&x,n);return;}}
    if(__builtin_expect((a&7)==0,1)){{
        uint64_t lo=sn_ldo64((const void*)(uintptr_t)a);          /* ordered first half */
        uint64_t hi=sn_ldp64((const void*)(uintptr_t)(a+8));      /* plain second half  */
        memcpy(v,&lo,8);memcpy(v+8,&hi,8);return;
    }}
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy(v,(const void*)(uintptr_t)a,16);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}}
SN_INLINE void sn_vstore(SeNt *c,uint64_t a,const uint8_t *v,unsigned n){{(void)c;
    if(n<=8){{uint64_t x=0;memcpy(&x,v,n);sn_store(c,a,x,n);return;}}
    if(__builtin_expect((a&7)==0,1)){{
        uint64_t lo,hi;memcpy(&lo,v,8);memcpy(&hi,v+8,8);
        sn_stp64((void*)(uintptr_t)a,lo);                         /* plain first half  */
        sn_sto64((void*)(uintptr_t)(a+8),hi);                     /* ordered last half */
        return;
    }}
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy((void*)(uintptr_t)a,v,16);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}}
#else
/* x86-64 HOST: native TSO; identical to the default plain forms (oracle unchanged). */
{_PLAIN_ACCESS}
#endif
'''


def _atomic_acqrel_helpers():
    """--tso atomic-acqrel: the ldapr-stlr mapping expressed as C11 acquire loads / release
    stores instead of volatile inline asm. Same hardware instructions class (LDAPR/LDAPRB/
    LDAPRH + STLR/STLRB/STLRH with +rcpc; LDAPUR/STLUR with immediate offsets when built with
    FEAT_LRCPC2, e.g. -march=armv8.4-a+rcpc), same alignment branch + cold seq_cst fallback,
    same 16-byte half order. Ordering argument: tools/se64/tso/ATOMIC-ACQREL.md."""
    t = _ordered_helpers('ldapr', 'stlr')
    t = t.replace('''/* Ordered accessors. NOTE: LDAPR/LDAR/STLR exist only in 32/64-bit forms; byte and
 * halfword accesses use the RCsc LDARB/LDARH/STLRB/STLRH forms (stronger = sound).
 * Every accessor is volatile inline asm: never merged, hoisted or sunk by the compiler. */''',
                  '''/* Ordered accessors (atomic-acqrel): C11 __ATOMIC_ACQUIRE loads / __ATOMIC_RELEASE stores.
 * The compiler may move code only as C11 acquire/release permits (= what RCpc hardware
 * already permits for LDAPR/STLR). Unlike ldapr-stlr, BOTH 8-byte halves of a 16-byte access
 * are ordered (acquire/acquire, release/release): ldapr-stlr's plain second load half may be
 * satisfied after a later load and its plain first store half may become visible before an
 * earlier store (hardware RCpc permits both); here every 8-byte component obeys TSO. */''')
    rep = {
        'sn_ldo8 (const void*p){uint8_t  v;__asm__ volatile("ldarb  %w0,[%1]":"=r"(v):"r"(p):"memory");return v;}':
        'sn_ldo8 (const void*p){return __atomic_load_n((const uint8_t*)p,__ATOMIC_ACQUIRE);}',
        'sn_ldo16(const void*p){uint16_t v;__asm__ volatile("ldarh  %w0,[%1]":"=r"(v):"r"(p):"memory");return v;}':
        'sn_ldo16(const void*p){return __atomic_load_n((const uint16_t*)p,__ATOMIC_ACQUIRE);}',
        'sn_ldo32(const void*p){uint32_t v;__asm__ volatile("ldapr %w0,[%1]":"=r"(v):"r"(p):"memory");return v;}':
        'sn_ldo32(const void*p){return __atomic_load_n((const uint32_t*)p,__ATOMIC_ACQUIRE);}',
        'sn_ldo64(const void*p){uint64_t v;__asm__ volatile("ldapr  %0,[%1]":"=r"(v):"r"(p):"memory");return v;}':
        'sn_ldo64(const void*p){return __atomic_load_n((const uint64_t*)p,__ATOMIC_ACQUIRE);}',
        'sn_ldp64(const void*p){uint64_t v;__asm__ volatile("ldr   %0,[%1]":"=r"(v):"r"(p):"memory");return v;}':
        'sn_ldp64(const void*p){return __atomic_load_n((const uint64_t*)p,__ATOMIC_ACQUIRE);}',
        'sn_stp64(void*p,uint64_t v){__asm__ volatile("str   %0,[%1]"::"r"(v),"r"(p):"memory");}':
        'sn_stp64(void*p,uint64_t v){__atomic_store_n((uint64_t*)p,v,__ATOMIC_RELEASE);}',
        'sn_sto8 (void*p,uint8_t  v){__asm__ volatile("stlrb %w0,[%1]"::"r"(v),"r"(p):"memory");}':
        'sn_sto8 (void*p,uint8_t  v){__atomic_store_n((uint8_t*)p,v,__ATOMIC_RELEASE);}',
        'sn_sto16(void*p,uint16_t v){__asm__ volatile("stlrh %w0,[%1]"::"r"(v),"r"(p):"memory");}':
        'sn_sto16(void*p,uint16_t v){__atomic_store_n((uint16_t*)p,v,__ATOMIC_RELEASE);}',
        'sn_sto32(void*p,uint32_t v){__asm__ volatile("stlr %w0,[%1]"::"r"(v),"r"(p):"memory");}':
        'sn_sto32(void*p,uint32_t v){__atomic_store_n((uint32_t*)p,v,__ATOMIC_RELEASE);}',
        'sn_sto64(void*p,uint64_t v){__asm__ volatile("stlr  %0,[%1]"::"r"(v),"r"(p):"memory");}':
        'sn_sto64(void*p,uint64_t v){__atomic_store_n((uint64_t*)p,v,__ATOMIC_RELEASE);}',
    }
    for a, b in rep.items():
        if a not in t:
            raise ValueError('atomic-acqrel: accessor template drifted: ' + a[:40])
        t = t.replace(a, b)
    if '__asm__' in t:
        raise ValueError('atomic-acqrel: inline asm left in accessors')
    return t


def _lse2_ordered_helpers(ld, st):
    """FEAT_LSE2 variant: ordered accesses are single-copy atomic and do NOT fault for
    unaligned-within-16B addresses, so 2/4/8-byte accesses drop the alignment branch
    (a 16-byte crossing still faults -> MMU stop; 16B vector keeps the 8-alignment
    branch because ANY 8-unaligned 16B access crosses a 16B boundary)."""
    t = _ordered_helpers(ld, st)
    return t.replace('case 2:if(__builtin_expect((a&1)==0,1))return sn_ldo16((const void*)(uintptr_t)a);break;',
                     'case 2:return sn_ldo16((const void*)(uintptr_t)a);') \
            .replace('case 4:if(__builtin_expect((a&3)==0,1))return sn_ldo32((const void*)(uintptr_t)a);break;',
                     'case 4:return sn_ldo32((const void*)(uintptr_t)a);') \
            .replace('default:if(__builtin_expect((a&7)==0,1))return sn_ldo64((const void*)(uintptr_t)a);break;',
                     'default:return sn_ldo64((const void*)(uintptr_t)a);') \
            .replace('case 2:if(__builtin_expect((a&1)==0,1)){sn_sto16((void*)(uintptr_t)a,(uint16_t)v);return;}break;',
                     'case 2:sn_sto16((void*)(uintptr_t)a,(uint16_t)v);return;') \
            .replace('case 4:if(__builtin_expect((a&3)==0,1)){sn_sto32((void*)(uintptr_t)a,(uint32_t)v);return;}break;',
                     'case 4:sn_sto32((void*)(uintptr_t)a,(uint32_t)v);return;') \
            .replace('default:if(__builtin_expect((a&7)==0,1)){sn_sto64((void*)(uintptr_t)a,v);return;}break;',
                     'default:sn_sto64((void*)(uintptr_t)a,v);return;')


def _dmb_accesses():
    return '''#if defined(__aarch64__)
/* plain accesses + per-access DMB (TSO, no alignment requirement):
 * load  = LDR then DMB ISHLD (orders this load with all later loads/stores);
 * store = DMB ISHST then STR (orders all earlier stores with this store). */
SN_INLINE uint64_t sn_load(SeNt *c,uint64_t a,unsigned n){(void)c;
    uint64_t v;
    switch(n){
    case 1:v=__atomic_load_n((const uint8_t*)(uintptr_t)a,__ATOMIC_RELAXED);break;
    case 2:{uint16_t x;__atomic_load((const uint16_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);v=x;break;}
    case 4:{uint32_t x;__atomic_load((const uint32_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);v=x;break;}
    default:{uint64_t x;__atomic_load((const uint64_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);v=x;}}
    __atomic_thread_fence(__ATOMIC_ACQUIRE);   /* dmb ishld */
    return v;
}
SN_INLINE void sn_store(SeNt *c,uint64_t a,uint64_t v,unsigned n){(void)c;
    __atomic_thread_fence(__ATOMIC_RELEASE);   /* dmb ishst */
    switch(n){
    case 1:__atomic_store_n((uint8_t*)(uintptr_t)a,(uint8_t)v,__ATOMIC_RELAXED);break;
    case 2:{uint16_t x=(uint16_t)v;__atomic_store((uint16_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);break;}
    case 4:{uint32_t x=(uint32_t)v;__atomic_store((uint32_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);break;}
    default:__atomic_store((uint64_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);break;}
}
SN_INLINE void sn_vload(SeNt *c,uint64_t a,uint8_t *v,unsigned n){(void)c;memset(v,0,16);
    memcpy(v,(const void*)(uintptr_t)a,n);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);   /* dmb ishld */
}
SN_INLINE void sn_vstore(SeNt *c,uint64_t a,const uint8_t *v,unsigned n){(void)c;
    __atomic_thread_fence(__ATOMIC_RELEASE);   /* dmb ishst */
    memcpy((void*)(uintptr_t)a,v,n);
}
#else
/* x86-64 HOST: native TSO; identical to the default plain forms. */
{_PLAIN_ACCESS}
#endif
'''.replace('{_PLAIN_ACCESS}', _PLAIN_ACCESS)


def tso_accesses(mode: str, unaligned: str = 'branch') -> str:
    """Replacement text of the sn_load/sn_store/sn_vload/sn_vstore block for --tso MODE."""
    banner = (f'/* x86-TSO mapping "{mode}" (unaligned={unaligned}) - generated by native_tier64.py --tso.\n'
              ' * Semantics and correctness arguments: tools/se64/tso/OPTIONS.md. The repo default\n'
              ' * native_tier64.h (serial profile) stays plain/relaxed; this variant header is written\n'
              ' * into the output directory and shadows it for the generated units. */\n')
    cls = mode.endswith('-class') or mode.endswith('-class-ro')
    core = mode.removesuffix('-class').removesuffix('-class-ro')
    if core == 'ldar-stlr':
        acc = (_lse2_ordered_helpers('ldar', 'stlr') if unaligned == 'lse2'
               else _ordered_helpers('ldar', 'stlr'))
    elif core == 'ldapr-stlr':
        acc = (_lse2_ordered_helpers('ldapr', 'stlr') if unaligned == 'lse2'
               else _ordered_helpers('ldapr', 'stlr'))
        acc = ('#if defined(__aarch64__) && !defined(__ARM_FEATURE_RCPC)\n'
               '#error "tso ldapr-stlr requires -march=armv8-a+rcpc (FEAT_LRCPC)"\n'
               '#endif\n') + acc
    elif core == 'atomic-acqrel':
        if unaligned != 'branch':
            raise ValueError('tso atomic-acqrel supports only --tso-unaligned branch')
        acc = ('#if defined(__aarch64__) && !defined(__ARM_FEATURE_RCPC)\n'
               '#error "tso atomic-acqrel requires -march=armv8-a+rcpc (FEAT_LRCPC) so acquire loads are LDAPR"\n'
               '#endif\n') + _atomic_acqrel_helpers()
    elif core == 'dmb':
        acc = _dmb_accesses()
    else:
        raise ValueError('tso mode ' + mode)
    priv = ''
    if cls:
        priv = ('/* Private-class accesses (option c: generator-proven thread-private sites -\n'
                ' * RSP-derived stack addresses with no escape, read-only image loads). Plain forms,\n'
                ' * identical to the serial-profile default. */\n' +
                '\n'.join(
                    t.replace('sn_load(', 'sn_load_p(').replace('sn_store(', 'sn_store_p(')
                     .replace('sn_vload(', 'sn_vload_p(').replace('sn_vstore(', 'sn_vstore_p(')
                    for t in _PLAIN_ACCESS.rstrip().split('\n\n')) + '\n')
    return banner + acc + priv


# ---- option (c): per-access-class privatization on the emitted unit text ----------------------
_ADDR_STACK = r'(?:\(UINT64_C\(0x[0-9a-f]+\)\+\(sn_reg\(c,4,64,0\)\*1\)\)|c->r\[4\]|L\.r\[4\])'
_SITE_STACK = re.compile(r'sn_(load|store|vload|vstore)\(c,' + _ADDR_STACK + r'(?=[,)])')
_ADDR_CONST = r'\(UINT64_C\(0x([0-9a-f]+)\)(?:\+UINT64_C\(0x([0-9a-f]+)\))?\)'
_SITE_RO = re.compile(r'sn_(load|vload)\(c,' + _ADDR_CONST + r'(?=[,)])')
_R4_MENTION = re.compile(r'sn_reg\(c,4,|(?:[cCL]->|L\.)r\[4\]')
_ALLOWED = [re.compile(p) for p in (
    _SITE_STACK.pattern,
    r'(?:[cL]->|L\.)r\[4\][+-]=\d+;',
    r'(?:L\.r\[4\]=C->r\[4\]|C->r\[4\]=L\.r\[4\]);',
    r'const uint64_t rsp0=C->r\[4\];',
    r'\(void\)rsp0;',
    r'\b[abt]=sn_reg\(c,4,64,0\);',
    r'sn_put\(c,4,64,0,[^;]{0,200}\);',
)]
_PUT4 = re.compile(r'sn_put\(c,4,64,0,([^;]{0,200})\);')


def _function_spans(text):
    """(start, end) of each emitted NT function body ('NT_FN int nt_...')."""
    out = []
    for m in re.finditer(r'NT_FN int nt_[0-9a-f]+\(SeCpu \*C\)\{', text):
        if out:
            out[-1] = (out[-1][0], m.start())
        out.append((m.start(), len(text)))
    return out


def _stack_private_ok(ftext):
    """C1-C3 (conservative textual form, see OPTIONS.md section 4): every RSP use in the
    function is (a) the address of a memory access, (b) an RSP update whose value is
    RSP-derived (constant delta / push-pop / a value loaded from RSP in the SAME line),
    or (c) the entry/publish/reload protocol lines. Anything else (lea r,[rsp+d], mov
    esp,eax, passing RSP to a helper, 32-bit RSP reads) disqualifies the function."""
    for line in ftext.split('\n'):
        rsp_locals = set(re.findall(r'\b([abt])=sn_reg\(c,4,64,0\);', line))
        for m in _PUT4.finditer(line):
            rhs = m.group(1)
            if 'sn_reg(c,4,64,0)' not in rhs and not any(re.search(r'\b%s\b' % x, rhs) for x in rsp_locals):
                return False
        covered = [span for pat in _ALLOWED for span in pat.finditer(line)]
        for m in _R4_MENTION.finditer(line):
            if not any(c.start() <= m.start() and m.end() <= c.end() for c in covered):
                return False
    return True


def privatize_text(text, ro_ranges):
    """Rewrite generator-proven private sites to the plain _p forms. Returns (text, stats)."""
    stats = Counter()
    spans = _function_spans(text)
    out = [text[:spans[0][0]]] if spans else [text]
    for s, e in spans:
        ftext = text[s:e]
        ok = _stack_private_ok(ftext)
        def sub_stack(m, ok=ok):
            if ok:
                stats['priv_' + m.group(1)] += 1
                return 'sn_%s_p(c,%s' % (m.group(1), m.group(0)[len('sn_%s(c,' % m.group(1)):])
            stats['shared_' + m.group(1)] += 1
            return m.group(0)
        def sub_ro(m, ok=ok):
            if not ok:
                stats['shared_' + m.group(1)] += 1
                return m.group(0)
            target = (int(m.group(2), 16) + (int(m.group(3), 16) if m.group(3) else 0)) & ((1 << 64) - 1)
            if any(lo <= target < hi for lo, hi in ro_ranges):
                stats['priv_ro_' + m.group(1)] += 1
                return 'sn_%s_p(c,%s' % (m.group(1), m.group(0)[len('sn_%s(c,' % m.group(1)):])
            stats['shared_' + m.group(1)] += 1
            return m.group(0)
        ftext = _SITE_STACK.sub(sub_stack, ftext)
        ftext = _SITE_RO.sub(sub_ro, ftext)
        out.append(ftext)
    return ''.join(out), stats


def ro_ranges(image):
    """(lo,hi) of the pinned image's read-only sections (no IMAGE_SCN_MEM_WRITE)."""
    out = []
    for s in image.pe.sections:
        if not (s.Characteristics & 0x80000000):
            lo = image.base + s.VirtualAddress
            out.append((lo, lo + max(s.Misc_VirtualSize, 1)))
    return out


def header64(runtime: str, fpcore: str = '', tso: str = 'off', unaligned: str = 'branch',
             vector_fp: bool = False, vector_int: bool = False) -> str:
    names = {n: 'sn_' + n[3:] for n in CLONE_RUNTIME + CLONE_PURE}
    names.update({'se_store': 'sn_store', 'se_load': 'sn_load', 'se_fp_scalar': 'sn_fp_scalar'})
    exact = dict(names)
    exact.update({n: 'sn_' + n[3:] + '_x' for n in CLONE_EXACT})
    prelude = PRELUDE
    if tso != 'off':
        prelude = _access_re.sub(lambda m: tso_accesses(tso, unaligned), prelude, count=1)
    parts = [prelude]
    decls = []
    for name in CLONE_PURE:
        text = _extract(runtime, name, None)
        text = _rename_all(text, names)
        parts.append(re.sub(r'^static inline ', 'SN_INLINE ', text))
    for name in CLONE_RUNTIME:
        text = _extract(runtime, name)
        text = re.sub(r'SeCpu\s*\*\s*c\b', 'SeNt *c', text, count=1)
        text = _rename_all(text, names)
        text = re.sub(r'^static inline (__attribute__\(\(always_inline\)\) )?', 'SN_INLINE ', text)
        parts.append(text)
    parts.append(FP_GLUE)
    for name in CLONE_EXACT:
        text = _extract(runtime, name)
        text = re.sub(r'SeCpu\s*\*\s*c\b', 'SeNt *c', text, count=1)
        text = _rename_all(text, exact)
        text = re.sub(r'^static inline (__attribute__\(\(always_inline\)\) )?', 'SN_INLINE ', text)
        parts.append(text)
    parts.append(FP_NATIVE2)
    if vector_fp:
        parts.append(VFP_GLUE)
    if vector_int:
        parts.append(VINT_GLUE)
    # forward declarations (clone order follows runtime.h, callers may precede callees)
    for name in CLONE_RUNTIME:
        sig = _extract(runtime, name).split('{', 1)[0]
        sig = re.sub(r'SeCpu\s*\*\s*c\b', 'SeNt *c', sig, count=1)
        sig = _rename_all(sig, names)
        sig = re.sub(r'^static inline (__attribute__\(\(always_inline\)\) )?', 'static inline ', sig.strip())
        decls.append(sig + ';')
    decls.append('static inline int sn_fp_scalar(SeNt *c,unsigned op,uint64_t a,uint64_t b,uint64_t *out);')
    return parts[0] + '\n'.join(decls) + '\n' + '\n'.join(parts[1:]) + '\n' + EPILOGUE


# ----------------------------------------------------------------------------------------------
# Analysis
# ----------------------------------------------------------------------------------------------
NGPR, XBASE, MX, GS = 16, 16, 32, 33
# Win64 callee-saved units (plan 4.4 v2): RBX,RBP,RDI,RSI,R12-R15 + XMM6-15. RSP and MXCSR keep
# v1 semantics (RSP is the NT protocol's own channel, MXCSR is published at every sync anyway).
CS_GPR_UNITS = frozenset({3, 5, 6, 7, 12, 13, 14, 15})
CS_XMM_UNITS = frozenset(range(XBASE + 6, XBASE + 16))
CS_UNITS = CS_GPR_UNITS | CS_XMM_UNITS
ALL_UNITS = frozenset(range(34))
CLOBBER = frozenset(range(33))  # a call/slow statement may change every unit except GS
FLAG_BITS = {'CF': 1, 'PF': 4, 'AF': 16, 'ZF': 64, 'SF': 128, 'OF': 2048}
COND_FLAGS = {0: 'OF', 1: 'OF', 2: 'CF', 3: 'CF', 4: 'ZF', 5: 'ZF', 6: 'CF|ZF', 7: 'CF|ZF', 8: 'SF', 9: 'SF',
              10: 'PF', 11: 'PF', 12: 'SF|OF', 13: 'SF|OF', 14: 'ZF|SF|OF', 15: 'ZF|SF|OF'}
FULL_XMM_WRITE = {'movaps', 'movups', 'movapd', 'movupd', 'movdqa', 'movdqu', 'movd', 'movq', 'lddqu',
                  'cvtdq2pd', 'cvtpd2ps', 'cvtps2pd', 'cvtdq2ps', 'cvtps2dq', 'cvttps2dq', 'pshufd'}
CALL_RE = re.compile(r'\b([A-Za-z_][A-Za-z_0-9]*)\s*\(')
FIELD_RE = re.compile(r'\bc->([a-z_]+)')
FIELDS_FAST = {'r', 'xmm', 'error', 'flags', 'defined_flags', 'mxcsr', 'gs_base'}


def _flagmask(names):
    m = 0
    for n in names.split('|'):
        m |= FLAG_BITS[n]
    return m


ALLFLAGS = sum(FLAG_BITS.values())


class Ineligible(Exception):
    pass


# IAT slots of DATA imports whose target cannot be identity-mapped on the device (msvcp140 codecvt::id cell at
# 0x70010014a0 lies inside Android's host mmap zone). A function that loads such a slot stays Tier-0, whose
# region-checked accesses reach the host-backed cell (nt_driver64.h exempts the cell from the identity check).
NONIDENTITY_DATA_SLOTS = {0x141750750}


def _reads_nonidentity_slot(ins):
    from capstone import x86
    for op in ins.operands:
        if op.type == x86.X86_OP_MEM and op.mem.base and ins.reg_name(op.mem.base) == 'rip' and not op.mem.index:
            if ins.address + ins.size + op.mem.disp in NONIDENTITY_DATA_SLOTS:
                return True
    return False


def _capstone_flags(ins):
    from capstone import x86
    e = ins.eflags
    rd = kill = 0
    for name, bit in FLAG_BITS.items():
        short = name[0]
        t = getattr(x86, f'X86_EFLAGS_TEST_{name}', 0) | getattr(x86, f'X86_EFLAGS_PRIOR_{name}', 0)
        w = (getattr(x86, f'X86_EFLAGS_MODIFY_{name}', 0) | getattr(x86, f'X86_EFLAGS_RESET_{name}', 0) |
             getattr(x86, f'X86_EFLAGS_SET_{name}', 0) | getattr(x86, f'X86_EFLAGS_UNDEFINED_{name}', 0))
        if e & t:
            rd |= bit
        if e & w:
            kill |= bit
    if not rd and not kill and G.get('test_mem_flags') and ins.mnemonic == 'test' \
            and any(op.type == x86.X86_OP_MEM for op in ins.operands):
        # --test-mem-flags (arm O1 census, se64-glm-ntresid2): capstone 5.0.7 reports
        # eflags == 0 for TEST whose first operand is MEMORY (`test word ptr [rax+0xc8],cx`,
        # `test byte ptr [mem],imm8`) while every other flag-writing ALU form (cmp/add/sub/
        # or/and/xor/adc/sbb/inc/dec/neg/bt/shl/sar/imul/xadd/cmpxchg, any operand mix)
        # reports the correct mask. The gap makes the analyser believe the TEST does not
        # define its flags, so a downstream conditional jump pulls them across the preceding
        # call and the whole function raises Ineligible('flags live after call') - exactly
        # what keeps the merged 0x140fd8190 record-loop family (and 33 more) out of NT on
        # full24. SDM TEST = the register form's semantics: SF/ZF/PF set from the result,
        # CF/OF cleared, AF undefined -> read none, destroy all six; we take the mask from
        # capstone's OWN `test reg,reg` answer (decoded once) so the model stays the one the
        # tool already uses everywhere else. The trigger is future-proof: once capstone
        # reports the real mask the branch is dead (rd/kill already non-zero). The RUNTIME
        # model needs no change - lift.py lifts `test` through se_logic, which sets
        # c->flags/defined_flags exactly; only the eligibility liveness was wrong.
        kill = _test_reg_kill_mask()
        G['test_mem_flags_lookups'] = G.get('test_mem_flags_lookups', 0) + 1
    return rd, kill


_TEST_REG_KILL_MASK = []


def _test_reg_kill_mask():
    """capstone's own kill mask for `test r64,r64` (48 85 ff), computed once through the
    same X86_EFLAGS_* bit walk _capstone_flags uses."""
    if not _TEST_REG_KILL_MASK:
        from capstone import Cs, CS_ARCH_X86, CS_MODE_64
        md = Cs(CS_ARCH_X86, CS_MODE_64)
        md.detail = True
        for i in md.disasm(b'\x48\x85\xff', 0):
            mask = _capstone_flags_nogap(i)
            _TEST_REG_KILL_MASK.append(mask)
            break
        if not _TEST_REG_KILL_MASK:      # unreachable: 48 85 ff always decodes
            _TEST_REG_KILL_MASK.append((_flagmask('CF|PF|AF|ZF|SF|OF'),))
    return _TEST_REG_KILL_MASK[0]


def _capstone_flags_nogap(ins):
    """_capstone_flags without the --test-mem-flags extension (reference path used to
    derive the register-form mask)."""
    from capstone import x86
    e = ins.eflags
    kill = 0
    for name, bit in FLAG_BITS.items():
        w = (getattr(x86, f'X86_EFLAGS_MODIFY_{name}', 0) | getattr(x86, f'X86_EFLAGS_RESET_{name}', 0) |
             getattr(x86, f'X86_EFLAGS_SET_{name}', 0) | getattr(x86, f'X86_EFLAGS_UNDEFINED_{name}', 0))
        if e & w:
            kill |= bit
    return kill


def _mnemonic(ins):
    n = ins.mnemonic
    if n in ('bnd jae', 'bnd jne', 'bnd ret', 'bnd jmp', 'bnd call'):
        n = n.removeprefix('bnd ')
    if n == 'repz ret' and bytes(ins.bytes) == b'\xf3\xc3':
        n = 'ret'
    return n


class Info:
    __slots__ = ('pc', 'ins', 'kind', 'text', 'use', 'kill', 'maywrite', 'frd', 'fkill', 'succ', 'target',
                 'helpers', 'extras', 'imp')


def iat_slots(image):
    """{IAT slot: (canonical import index, thunk)} of the pinned image. The loader fills each
    slot with its thunk; the canonical order (PE import order: dll order, symbol order) is the
    same law the driver's se64_import_table64 uses (nt_import_fns64.py), so index i here is
    row i there - verified 1:1 against the driver-side thunks.txt of the pinned build."""
    out = {}
    rank = 0
    for dll in image.imports():
        for sym in dll['symbols']:
            out[int(sym['iat'], 16)] = (rank, 0x7001000000 + 16 * rank)
            rank += 1
    return out


def import_stubs(image, iat):
    """{stub address: (canonical import index, thunk)} of every 6-byte `jmp [rip+disp32]`
    trampoline whose target is an IAT slot - the classic PE import stub (R21 par6 step 3).
    `call rel32` to such a stub is exactly `call [slot]`: the same return address is pushed,
    the stub has no other effect, and control lands in the slot's loader-filled thunk - so
    the site gets the same direct-import ladder as the rip-relative icall form (Tier 1 for
    DIRECT|TURNFREE64 rows: no turn; Tier 2 under the legacy turn; NULL = se_call). On the
    game image this retires the last turn-bound import routes of the N3m JobThread tops
    (fmodf 135 + powf 42 `call rel32`->stub sites inside NT-eligible functions; every
    rip-relative icall site was already Tier 1). No stub is an unwind function start (0/995
    on the pinned image), so the NT-callee route never competes for a stub target."""
    out = {}
    for s in image.pe.sections:
        if not (s.Characteristics & 0x20000000):
            continue
        blob = image.data[s.VirtualAddress:s.VirtualAddress + s.SizeOfRawData]
        base_va = image.base + s.VirtualAddress
        at = blob.find(b'\xff\x25')
        while at != -1:
            if at + 6 <= len(blob):
                rel = int.from_bytes(blob[at + 2:at + 6], 'little', signed=True)
                slot = base_va + at + 6 + rel
                if slot in iat:
                    out[base_va + at] = iat[slot]
            at = blob.find(b'\xff\x25', at + 1)
    return out


def _ntck(ret):
    """NT->NT return check. v1: `if(NT_UNLIKELY(rc|(C->rip!=ret)))`. --call-check-split
    (ntcall1): `if(NT_UNLIKELY(rc)||NT_UNLIKELY(C->rip!=ret))` - the same predicate and the
    same bubble target, but clang emits cbnz w0 + ldr/cmp/b.ne (4 ARM) instead of
    ldr/cmp/cset/orr/cbnz (5 ARM). Default OFF = byte-identical."""
    if G.get('call_check_split'):
        return f'if(NT_UNLIKELY(rc)||NT_UNLIKELY(C->rip!={ret}))'
    return f'if(NT_UNLIKELY(rc|(C->rip!={ret})))'


def _ntck3(ret):
    """Import return check `rc|C->error|(C->rip!=ret)`; --call-check-split: three unlikely
    short-circuit branches, same predicate (the fields are plain loads without side effects),
    same failure block. Default OFF = byte-identical."""
    if G.get('call_check_split'):
        return f'if(NT_UNLIKELY(rc)||NT_UNLIKELY(C->error)||NT_UNLIKELY(C->rip!={ret}))'
    return f'if(NT_UNLIKELY(rc|C->error|(C->rip!={ret})))'


def analyse(fn, max_instructions=6000, iat=None, stubs=None, abi2=None, abi2_pub=False, inl=None):
    """Return (infos ordered by pc, live-in units) or raise Ineligible. iat (opt-in,
    --direct-imports): mark rip-relative `call [rip+IAT]` sites whose loader-filled value is
    a known import thunk; calls through registers keep the se_call route. stubs (opt-in,
    same gate): also mark `call rel32` to a PE import stub (a 6-byte `jmp [rip+IAT]`
    trampoline) and import tail transfers (`jmp rel32` to a stub, `jmp [rip+IAT]`) - the
    same ladder, tail form without the push (the guest return address is already placed).
    inl (opt-in, --inline-leaves): {callee: inline summary} of proven NT leaves (see
    inline_leaf_summary); a direct `call rel32` to such a callee becomes kind 'inl' - NOT a
    sync point: the callee body is emitted inside this function on the caller's locals.
    abi2 (opt-in, --abi-v2): {callee: PRE} preservation-proof sets of the NT callees; a
    direct call to a summarised callee keeps the provably-preserved callee-saved units live
    in L across the call and skips their after-call reload (extras[4] carries the R skip
    set for the emitter; extras[3] is always empty - the publish is never skipped). Default
    None = v1, byte-identical."""
    from lift import REGS, CONDS, Unsupported
    from capstone import x86
    if fn.untranslated:
        raise Ineligible('untranslated instruction')
    if fn.prefix_stops:
        raise Ineligible('prefix stop')
    if len(fn.instructions) > max_instructions:
        raise Ineligible('size')
    pcs = sorted(fn.instructions)
    pcset = set(pcs)
    infos = {}
    for pc in pcs:
        ins = fn.instructions[pc]
        n = _mnemonic(ins)
        I = Info()
        I.pc, I.ins, I.target, I.extras, I.imp = pc, ins, None, (), None
        I.use, I.kill, I.maywrite = set(), set(), set()
        I.frd, I.fkill = 0, 0
        I.succ = []
        I.helpers = set()
        nxt = pc + ins.size
        ops = ins.operands
        if _reads_nonidentity_slot(ins):
            raise Ineligible('nonidentity data import')
        # ---- control transfers handled by NT itself
        if n == 'ret':
            I.kind = 'ret'
        elif n in ('int3', 'ud2'):
            I.kind = 'trap'
        elif n == 'call':
            if ops[0].type == x86.X86_OP_IMM:
                I.kind, I.target = 'call', ops[0].imm
                if stubs is not None:
                    # R21 par6: `call rel32` to an import stub == `call [slot]` (same pushed
                    # return, no other stub effect) -> the same direct-import ladder.
                    hit = stubs.get(ops[0].imm)
                    if hit is not None:
                        I.imp = hit
            else:
                I.kind = 'icall'
                if iat is not None and ops[0].type == x86.X86_OP_MEM:
                    m0 = ops[0].mem
                    if m0.base and ins.reg_name(m0.base) == 'rip' and not m0.index:
                        hit = iat.get(pc + ins.size + m0.disp)
                        if hit is not None:
                            I.imp = hit
            I.succ = [nxt] if nxt in pcset else []
        elif n == 'jmp':
            if ops[0].type == x86.X86_OP_IMM:
                t = ops[0].imm
                if t in fn.tails:
                    I.kind, I.target = 'tail', t
                    if stubs is not None:
                        # tail call THROUGH an import stub (R21 par6): the tail ladder runs
                        # without the push - the guest return address is already in place.
                        hit = stubs.get(t)
                        if hit is not None:
                            I.imp = hit
                elif t in pcset:
                    I.kind, I.target, I.succ = 'jmp', t, [t]
                else:
                    raise Ineligible('jmp target not decoded')
            else:
                I.kind = 'ijmp'
                if iat is not None and ops[0].type == x86.X86_OP_MEM:
                    m0 = ops[0].mem
                    if m0.base and ins.reg_name(m0.base) == 'rip' and not m0.index \
                            and not fn.local_indirect_targets.get(pc):
                        # `jmp [rip+IAT]`: an import tail call, never a switch (an IAT slot
                        # is not a jump table; the local-target guard is the belt and braces)
                        hit = iat.get(pc + ins.size + m0.disp)
                        if hit is not None:
                            I.imp = hit
                I.succ = [p for p in fn.local_indirect_targets.get(pc, ()) if p in pcset]
        elif n.startswith('j') and n[1:] in CONDS:
            t = ops[0].imm
            I.frd = _flagmask(COND_FLAGS[CONDS[n[1:]]])
            if t in fn.tails:
                I.kind, I.target = 'jcc_tail', t
            elif t in pcset:
                I.kind, I.target = 'jcc', t
                I.succ.append(t)
            else:
                raise Ineligible('jcc target not decoded')
            if nxt in pcset:
                I.succ.append(nxt)
        else:
            text = fn.statement(ins)
            I.text = text
            if 'se_tail' in text or 'se_call' in text or 'se_ret' in text:
                raise Ineligible('transfer inside statement')
            calls = {x for x in CALL_RE.findall(text) if x not in KEYWORDS}
            fields = set(FIELD_RE.findall(text))
            I.helpers = calls
            gotos = [int(x, 16) for x in re.findall(r'goto L_([0-9a-f]+);', text)]
            fast = (not ('c->rip' in text or 'c->steps' in text or 'c->step_limit' in text)
                    and fields <= FIELDS_FAST and calls <= (SN_NAMES | PURE | TOKENS))
            if gotos:
                if not fast:
                    raise Ineligible('slow statement with goto')
                for g in gotos:
                    if g not in pcset:
                        raise Ineligible('statement goto target not decoded')
                I.succ.extend(gotos)
            I.kind = 'fast' if fast else 'slow'
            if nxt in pcset and n not in ('jmp',):
                I.succ.append(nxt)
        # ---- register effects
        if I.kind in ('fast', 'slow', 'call', 'icall', 'ijmp', 'ret', 'jcc', 'jcc_tail', 'jmp', 'tail', 'trap'):
            r, w = ins.regs_access()
            text = getattr(I, 'text', None) or ''
            for reg in r:
                name = ins.reg_name(reg)
                if name in REGS:
                    I.use.add(REGS[name][0])
                elif name.startswith('xmm'):
                    I.use.add(XBASE + int(name[3:]))
                elif name in ('rip', 'rflags', 'eflags', 'flags', 'cs', 'ds', 'es', 'ss'):
                    pass
                elif name == 'gs':
                    I.use.add(GS)
                elif name == 'mxcsr':
                    I.use.add(MX)
                else:
                    raise Ineligible('register ' + name)
            for reg in w:
                name = ins.reg_name(reg)
                if name in REGS:
                    idx, bits, _ = REGS[name]
                    I.maywrite.add(idx)
                    if bits >= 32 and I.kind != 'slow':
                        I.kill.add(idx)
                    else:
                        I.use.add(idx)
                elif name.startswith('xmm'):
                    x = XBASE + int(name[3:])
                    I.maywrite.add(x)
                    full = (n in FULL_XMM_WRITE or (n in ('movss', 'movsd') and len(ops) == 2 and ops[1].type == x86.X86_OP_MEM))
                    if full and ops and ops[0].type == x86.X86_OP_REG and ins.reg_name(ops[0].reg) == name and I.kind == 'fast':
                        I.kill.add(x)
                    else:
                        I.use.add(x)
                elif name in ('rip', 'rflags', 'eflags', 'flags'):
                    pass
                elif name == 'mxcsr':
                    I.maywrite.add(MX)
                    I.use.add(MX)
                else:
                    raise Ineligible('register write ' + name)
            # text-derived effects (authoritative for what the C code touches)
            for m in re.finditer(r'\bse_reg\(c,(\d+),', text):
                I.use.add(int(m.group(1)))
            for m in re.finditer(r'\bse_put\(c,(\d+),(\d+),', text):
                idx = int(m.group(1))
                I.maywrite.add(idx)
                if int(m.group(2)) < 32:
                    I.use.add(idx)
            for m in re.finditer(r'\bc->r\[(\d+)\]', text):
                I.use.add(int(m.group(1)))
                I.maywrite.add(int(m.group(1)))
            for m in re.finditer(r'\bc->xmm\[(\d+)\]', text):
                x = XBASE + int(m.group(1))
                I.maywrite.add(x)
                if x not in I.kill:
                    I.use.add(x)
            for h, (hr, hw) in HELPER_REGS.items():
                if h in I.helpers:
                    I.use |= hr
                    I.use |= hw
                    I.maywrite |= hw
            # a statement-level kill must be supported by the text: otherwise read-modify-write
            if I.kind == 'fast':
                for idx in list(I.kill):
                    if idx < NGPR and not re.search(r'\bse_put\(c,%d,(32|64),' % idx, text):
                        I.kill.discard(idx)
                        I.use.add(idx)
                    # conditional writers never kill
                if n.startswith('cmov') or n in ('bsr', 'bsf', 'cmpxchg') or n.startswith('rep'):
                    I.use |= I.kill
                    I.kill.clear()
            if n == 'stmxcsr':
                raise Ineligible('stmxcsr')
            if 'mxcsr' in text or (I.helpers & FP_HELPERS):
                I.use.add(MX)
                if n == 'ldmxcsr' or I.kind == 'slow':
                    I.maywrite.add(MX)
            if 'gs_base' in text:
                I.use.add(GS)
            # flags
            if I.kind in ('fast', 'slow'):
                rd, kl = _capstone_flags(ins)
                if (n.startswith(('sh', 'sa', 'ro', 'rc')) and len(ops) == 2 and ops[1].type != x86.X86_OP_IMM):
                    if G.get('flags_passthrough'):
                        # --flags-passthrough (arm O1 census, se64-glm-ntresid1): a
                        # variable-count shift is a CONDITIONAL overwrite (count==0
                        # preserves, count!=0 redefines). A preserved bit matters only
                        # when a downstream reader exists (live-out): liveness through it
                        # is live_in = out, i.e. rd=0/kl=0 pass-through. The old
                        # unconditional rd |= kl forced the whole kill set live-in EVEN
                        # WITH NO READER, which made every `call; mov ecx,eax; shr r,cl`
                        # count-scaling idiom (0x140fe2fca/0x140fe3000/0x140fe3036 - all
                        # three in the merged fragment's record loop) ineligible as
                        # 'flags live after call' with a live-out nobody produces. A REAL
                        # reader chain still reaches the call (out != 0 raises as before);
                        # MSVC never keeps flags meaningful across an ABI call, so the
                        # refinement only unlocks bodies whose flagged liveness was an
                        # artifact of the loop-carry union. Default OFF keeps the exact
                        # old model (byte-identical eligibility and output).
                        kl = 0
                    else:
                        rd |= kl
                        kl = 0
                if n.startswith(('sh', 'sa', 'ro', 'rc')) and len(ops) == 2 and ops[1].type == x86.X86_OP_IMM:
                    mask = 63 if ops[0].size == 8 else 31
                    if (ops[1].imm & mask) == 0:
                        kl = 0
                if n.startswith('cmov') or n.startswith('set'):
                    k = n[4:] if n.startswith('cmov') else n[3:]
                    if k in CONDS:
                        rd |= _flagmask(COND_FLAGS[CONDS[k]])
                if n in ('adc', 'sbb', 'rcl', 'rcr'):
                    rd |= FLAG_BITS['CF']
                if 'c->flags' in text and I.kind == 'slow' and not (
                        G.get('rep_string_flags') and n in REP_STRING_MOVS):
                    # --rep-string-flags (arm full25 residual census, se64-glm-ntresid3):
                    # the REP byte string statements (lift_ext_simdint: `rep movsb`/
                    # `rep stosb`) mention c->flags ONLY for the direction-flag guard
                    # (c->flags & 0x400 -> SE_TRAP on DF=1) - the single flag the real
                    # instruction reads (SDM MOVS/STOS: arithmetic flags unaffected).
                    # The generic rule marks them as reading ALL six, so a
                    # `call; ...; rep movsb` chain with no producer between raises
                    # Ineligible('flags live after call') - the exact shape of the last
                    # two flag-reader families of full25 (0x141236610: call 0x141236c22
                    # then reader `rep movsb` at 0x141236c4d; 0x1412f9e00: call
                    # 0x1412fa13f then reader at 0x1412fa156). With the flag they model
                    # NO flag read - exactly the existing se_rep_stos* precedent
                    # (HELPER_REGS: those helpers read DF at runtime for the store
                    # direction and are modelled without any flag read). Within the
                    # declared profile DF=1 stops SE_TRAP at runtime either way, so the
                    # refinement only ever unlocks bodies whose flagged liveness was an
                    # artifact of the generic text rule. Emitted code is unchanged.
                    rd |= ALLFLAGS
                elif G.get('rep_string_flags') and n in REP_STRING_MOVS:
                    # the skip itself is the observable (parent-only counter; the fork
                    # pools do not cross it, like test_mem_flags_lookups).
                    G['rep_string_flags_sites'] = G.get('rep_string_flags_sites', 0) + 1
                if 'se_cond(' in text:
                    rd |= ALLFLAGS if not (n.startswith('cmov') or n.startswith('set')) else 0
                I.frd |= rd
                I.fkill = kl & ~rd if n not in ('adc', 'sbb') else kl
                if n in ('adc', 'sbb'):
                    I.fkill = kl
        infos[pc] = I
    order = [infos[p] for p in pcs]
    if inl:
        for I in order:
            if I.kind == 'call' and I.imp is None and I.target in inl and I.target != fn.address:
                S = inl[I.target]
                # the inlined body reads its live-in units and every unit it may write from
                # the CALLER's locals (a conditionally written unit keeps its old value, so
                # it must be valid in L; the mismatch path publishes it); RSP is pushed,
                # read and popped. Nothing is killed (RSP comes back to its old value only
                # on the matching ret).
                I.kind = 'inl'
                I.use = set(I.use) | set(S['use'])
                I.maywrite = set(I.maywrite) | set(S['maywrite'])
                I.kill = set()
    # ---- flag liveness (bitmask, eligibility only)
    live = {p: 0 for p in pcs}
    changed = True
    while changed:
        changed = False
        for I in reversed(order):
            out = 0
            for s in I.succ:
                out |= live[s]
            if I.kind in ('call', 'icall', 'inl'):
                if out:
                    raise Ineligible('flags live after call')
                val = 0
            elif I.kind in ('ret', 'tail', 'trap'):
                val = I.frd
            else:
                val = I.frd | (out & ~I.fkill)
            if val != live[I.pc]:
                live[I.pc] = val
                changed = True
    if live[fn.address]:
        raise Ineligible('flags live-in')
    # ---- may-stale forward analysis
    preds = {p: [] for p in pcs}
    for I in order:
        for s in I.succ:
            preds[s].append(I.pc)

    def _fixpoints(sout_ov=None, keep=None):
        """stale + publish + liveness. sout_ov: {pc: stale_out} override (unused by the
        shipped reload-only v2; kept for parity with the proof tooling). keep: {pc: K}
        units the call keeps alive in L across the sync (v2 reload skip): the kept units
        stay live across the call boundary so the local is not reloaded from C."""
        stale_in = {p: frozenset() for p in pcs}
        stale_out = {p: frozenset() for p in pcs}
        sync = ('call', 'icall', 'slow')
        changed = True
        while changed:
            changed = False
            for I in order:
                sin = frozenset().union(*[stale_out[q] for q in preds[I.pc]]) if preds[I.pc] else frozenset()
                if I.pc == fn.address:
                    sin = sin  # entry: nothing stale yet (plus loop back-edges)
                sout = frozenset() if I.kind in sync else (sin | I.maywrite)
                if sout_ov is not None and I.pc in sout_ov:
                    sout = sout_ov[I.pc]
                if sin != stale_in[I.pc] or sout != stale_out[I.pc]:
                    stale_in[I.pc], stale_out[I.pc] = sin, sout
                    changed = True
        publish = {}
        for I in order:
            st = (stale_in[I.pc] | I.maywrite) - {GS}
            if I.kind in ('call', 'icall'):
                publish[I.pc] = st | {4}
            elif I.kind == 'slow':
                publish[I.pc] = stale_in[I.pc] - {GS}
            elif I.kind in ('ret', 'tail'):
                publish[I.pc] = st | {4}
            elif I.kind in ('jcc_tail', 'ijmp'):
                # an import tail call (ijmp with I.imp) consumes the guest return like a ret
                publish[I.pc] = st | {4} if I.imp is not None else (stale_in[I.pc] | I.maywrite) - {GS}
            elif I.kind == 'inl':
                # --inline-leaves: published ONLY on the cold return-address-mismatch path
                # (the exact state a real call + nt_bubble64 would leave in C: the caller's
                # stale units, everything the callee may have written, RSP)
                publish[I.pc] = st | {4}
        lin = {p: frozenset() for p in pcs}
        lout = {p: frozenset() for p in pcs}
        changed = True
        while changed:
            changed = False
            for I in reversed(order):
                out = frozenset().union(*[lin[s] for s in I.succ]) if I.succ else frozenset()
                pub = publish.get(I.pc, frozenset())
                kp = keep.get(I.pc, frozenset()) if keep else frozenset()
                if I.kind in ('call', 'icall'):
                    val = frozenset(I.use) | pub | (out & {GS}) | kp
                elif I.kind == 'slow':
                    val = pub | (out & {GS})
                elif I.kind in ('ret', 'tail', 'trap'):
                    val = frozenset(I.use) | pub
                elif I.kind in ('jcc_tail', 'ijmp', 'inl'):
                    val = frozenset(I.use) | pub | (out - frozenset(I.kill))
                else:
                    val = frozenset(I.use) | (out - frozenset(I.kill))
                if val != lin[I.pc] or out != lout[I.pc]:
                    lin[I.pc], lout[I.pc] = val, out
                    changed = True
        return publish, lin, lout, stale_in

    publish, lin, lout, stale_in = _fixpoints()
    v2 = {}
    if abi2 is not None:
        # v2 (plan 4.4): at an NT->NT direct call whose callee provably preserves a
        # callee-saved unit, skip the after-call reload L.r[u]=C->r[u]: the local in L
        # stays authoritative across the call. The publish side is NOT skipped: a unit
        # dirty at the call is still published (v1 protocol). Skipping the publish too
        # is unsound - any Tier-0 observation point inside the callee subgraph (error /
        # poll / rip-escape return cascading into nt_bubble64, a slow-op body, an
        # import or dispatch) executes with the full C, whose copy of u is stale, and
        # the exact value exists only in the caller's L, which is already unwound
        # (replay-proven: 3 class-(a) page divergences on capsule run-3). With the
        # publish kept, PRE(callee) makes the skipped reload a pure dead move: after
        # the rc=0 / rip=next return C->r[u] still equals L.r[u].
        for I in order:
            if I.kind == 'call' and I.target in abi2:
                pre = abi2[I.target]
                if abi2_pub:
                    # --abi-v2-pub: only units PUBLISHED at this call (L was authoritative and
                    # just stored into C; the callee preserves C->r[u]) - the after-call reload
                    # rewrites the same value. No liveness change: no reload moves elsewhere.
                    R = frozenset(u for u in CS_UNITS if u in lout[I.pc] and u in pre and u in publish[I.pc])
                else:
                    R = frozenset(u for u in CS_UNITS if u in lout[I.pc] and u in pre)
                if R:
                    v2[I.pc] = R
        if v2 and not abi2_pub:
            # re-run only the liveness with the kept units live across the sync (the
            # local must survive the call); publish/stale stay exactly v1.
            publish, lin, lout, stale_in = _fixpoints(None, v2)
    for I in order:
        R = v2.get(I.pc, frozenset())
        I.extras = (publish.get(I.pc, frozenset()), lout[I.pc], stale_in[I.pc], frozenset(), R)
    return order, lin[fn.address]


# ----------------------------------------------------------------------------------------------
# ABI v2 (plan 4.4): callee-saved units across NT->NT direct calls
# ----------------------------------------------------------------------------------------------
def _abi2_classify(order):
    """One static pass over an analysed function -> (effects per pc, edges, tails, wild).
    Effects describe everything the local preservation proof needs:
      ('edge', t)  direct call: optimistic (fixpoint intersects the callee's proof)
      ('tail', t)  tail/jcc_tail to NT entry (edge at fixpoint time; else wildcard)
      ('clob',)    icall/import/se_call-style callee: every CS unit may change
      ('ret',)     check O1 (no CS unit modified on any path into this ret)
      ('save', tag, disp, u, w) / ('rest', tag, disp, u, w)
                   full-width spill/restore of CS unit u through rsp/rbp+disp (tag 'r'/'b');
                   w = 8 (GPR) or 16 (XMM). The absolute slot key is (tag, d, u, w) with
                   d = rspd - disp (rsp anchor at entry, rspd = bytes pushed) or rbpd - disp.
      ('mw', tag, disp)  memory write through rsp/rbp+disp (invalidates that slot key)
      ('mwu',)     memory write at an unknown address (invalidates every saved slot)
      ('push', u)  ('mw' at d = rspd+8, rspd += 8; save if u is a CS GPR)
      ('pop', u)   (restore from d = rspd, rspd -= 8)
      ('rspadj', d) / ('rspX',) / ('rbpX',) / ('anchor',) / ('rbp2rsp',) / ('leave',)
                   stack-pointer bookkeeping; 'X' = delta poisoned (slot keys stay valid,
                   absolute, but no new key can be computed from that base).

    The pass models exactly the instructions the NT body executes - it never consults
    .pdata/UNWIND info, so a callee WITHOUT unwind info (an x64 leaf picked up by
    --leaf-targets, a --data-code-pointers seed, an extra-image impl root) gets the same
    proof discipline as a .pdata function: whatever the emitted body really does to the
    callee-saved units is what the proof sees."""
    from capstone import x86
    from lift import REGS

    def rn(op):
        name = ins.reg_name(op.reg)
        if name in REGS:
            return REGS[name][0]
        if name.startswith('xmm'):
            return XBASE + int(name[3:])
        return None

    eff, edges, tails = {}, set(), set()
    wild = False
    for I in order:
        ins, k, n = I.ins, I.kind, _mnemonic(I.ins)
        ops = ins.operands
        e = []
        handled = set()  # CS units whose write the pattern effects model exactly
        rsp_handled = rbp_handled = False
        if k == 'call':
            e.append(('edge', I.target))
            rsp_handled = True  # pushes+pops the return address; net effect none
        elif k == 'icall':
            e.append(('clob', CS_UNITS))
            rsp_handled = True
        elif k in ('tail', 'jcc_tail'):
            e.append(('tail', I.target))
        elif k == 'ijmp':
            wild = True
        elif k == 'ret':
            e.append(('ret',))
            rsp_handled = True
        elif k == 'slow':
            e.append(('clob', I.maywrite & CS_UNITS))
            if 'se_store' in I.text or 'sn_store(' in I.text:
                e.append(('mwu',))
        elif k == 'fast':
            reg0 = ops[0].type == x86.X86_OP_REG
            reg1 = len(ops) > 1 and ops[1].type == x86.X86_OP_REG
            if n == 'push':
                u = rn(ops[0]) if reg0 else None
                if u in CS_GPR_UNITS and ops[0].size == 8:
                    e.append(('push', u))
                    handled.add(u)
                else:
                    e.append(('mw', 'r', -8))  # d = rspd - (-8) = rspd + 8
                    e.append(('rspadj', 8))
                rsp_handled = True
            elif n == 'pop':
                u = rn(ops[0]) if reg0 else None
                if u in CS_GPR_UNITS and ops[0].size == 8:
                    e.append(('pop', u))
                    handled.add(u)
                else:
                    e.append(('rspadj', -8))
                rsp_handled = True
            elif n in ('add', 'sub') and reg0 and rn(ops[0]) == 4 and len(ops) > 1 and ops[1].type == x86.X86_OP_IMM:
                e.append(('rspadj', -ops[1].imm if n == 'add' else ops[1].imm))
                rsp_handled = True
            elif n == 'lea' and reg0 and rn(ops[0]) == 4 and len(ops) > 1 and ops[1].type == x86.X86_OP_MEM:
                m = ops[1].mem
                if m.base and ins.reg_name(m.base) == 'rsp' and not m.index:
                    e.append(('rspadj', -m.disp))
                    rsp_handled = True
            elif n == 'leave':
                e.append(('leave',))
                rsp_handled = rbp_handled = True
            elif n == 'mov' and reg0 and rn(ops[0]) == 4:
                if reg1 and rn(ops[1]) == 5:
                    e.append(('rbp2rsp',))
                rsp_handled = True
            elif n == 'mov' and reg0 and rn(ops[0]) == 5:
                if reg1 and rn(ops[1]) == 4:
                    e.append(('anchor',))
                rbp_handled = True
            elif ops and ops[0].type == x86.X86_OP_MEM:
                m = ops[0].mem
                if m.base and not m.index:
                    base = ins.reg_name(m.base)
                    if base in ('rsp', 'rbp'):
                        tag = 'r' if base == 'rsp' else 'b'
                        u = rn(ops[1]) if reg1 else None
                        w = 16 if (u is not None and u >= XBASE) else 8
                        if (u in CS_GPR_UNITS and ops[1].size == 8) or \
                           (u in CS_XMM_UNITS and ops[1].size == 16 and n in FULL_XMM_WRITE):
                            e.append(('save', tag, m.disp, u, w))
                        else:
                            e.append(('mw', tag, m.disp))
                    else:
                        e.append(('mwu',))
                else:
                    e.append(('mwu',))
            elif reg0 and len(ops) > 1 and ops[1].type == x86.X86_OP_MEM:
                u = rn(ops[0])
                m = ops[1].mem
                if u in CS_UNITS and m.base and not m.index:
                    base = ins.reg_name(m.base)
                    if base in ('rsp', 'rbp'):
                        tag = 'r' if base == 'rsp' else 'b'
                        w = 16 if u >= XBASE else 8
                        full = (u in CS_GPR_UNITS and ops[0].size == 8) or \
                               (u in CS_XMM_UNITS and ops[0].size == 16 and n in FULL_XMM_WRITE)
                        if full:
                            e.append(('rest', tag, m.disp, u, w))
                            handled.add(u)
        if k == 'fast' and n == 'leave':
            handled.add(5)
        if not rsp_handled and 4 in I.maywrite:
            e.append(('rspX',))
        if not rbp_handled and 5 in I.maywrite:
            e.append(('rbpX',))
        e.append(('clob', (I.maywrite & CS_UNITS) - handled))
        eff[I.pc] = e
    return eff, edges, tails, wild


def _abi2_summarise(fn, order, live_in):
    """ABI v2 callee summary of one analysed function:
      pre_local  CS units preserved by this function's own frame discipline (O1-O3),
                 optimistic about direct callees (the fixpoint intersects their proofs);
      edges      direct call targets; tails tail-transfer targets (must be NT at fixpoint
                 time, else wildcard); wild = an ijmp escapes the NT->NT protocol.
    Non-convergence => no proof."""
    # ---- spill/restore discipline (PRE basis)
    eff, edges, tails, wild = _abi2_classify(order)
    viol = set()
    # (mod, saved, rspd, rbpd); mod = CS units whose value may differ from entry (may),
    # saved = slot keys (tag,d,u,w) that MUST hold the entry value of u.
    st = {I.pc: None for I in order}
    st[fn.address] = (frozenset(), frozenset(), 0, None)

    def transfer(sin, e):
        mod, sav, rspd, rbpd = sin
        for t in e:
            op = t[0]
            if op == 'clob':
                mod = mod | t[1]
            elif op == 'ret':
                pass  # checked by the caller via mod
            elif op == 'rspadj':
                rspd = rspd + t[1] if rspd is not None else None
            elif op == 'rspX':
                rspd = None
            elif op == 'rbpX':
                rbpd = None
            elif op == 'anchor':
                rbpd = rspd
            elif op == 'rbp2rsp':
                rspd = rbpd
            elif op == 'leave':
                if rbpd is not None:
                    if ('r', rbpd, 5, 8) in sav:
                        mod = mod - {5}
                    else:
                        mod = mod | {5}
                    rspd = rbpd - 8
                else:
                    mod = mod | {5}
                rbpd = None
            elif op == 'mwu':
                sav = frozenset()
            elif op == 'mw':
                _, tag, disp = t
                d = (rspd if tag == 'r' else rbpd)
                if d is None:
                    sav = frozenset()
                else:
                    dd = d - disp
                    sav = frozenset(s for s in sav if s[0] != tag or s[1] != dd)
            elif op == 'save':
                _, tag, disp, u, w = t
                d = (rspd if tag == 'r' else rbpd)
                if d is None:
                    sav = frozenset()
                else:
                    dd = d - disp
                    sav = frozenset(s for s in sav if s[0] != tag or s[1] != dd)
                    if u not in mod:
                        sav = sav | {(tag, dd, u, w)}
            elif op == 'rest':
                _, tag, disp, u, w = t
                d = (rspd if tag == 'r' else rbpd)
                if d is not None and (tag, d - disp, u, w) in sav:
                    mod = mod - {u}
                else:
                    mod = mod | {u}
            elif op == 'push':
                u = t[1]
                if rspd is None:
                    sav = frozenset()
                else:
                    dd = rspd + 8
                    sav = frozenset(s for s in sav if s[0] != 'r' or s[1] != dd)
                    if u not in mod:
                        sav = sav | {('r', dd, u, 8)}
                    rspd = rspd + 8
            elif op == 'pop':
                u = t[1]
                if rspd is not None:
                    if ('r', rspd, u, 8) in sav:
                        mod = mod - {u}
                    else:
                        mod = mod | {u}
                    rspd = rspd - 8
                else:
                    mod = mod | {u}
        return (mod, sav, rspd, rbpd)

    for _ in range(100):
        changed = False
        for I in order:
            sin = st[I.pc]
            if sin is None:
                continue
            if I.kind == 'ret':
                viol |= sin[0]
            sout = transfer(sin, eff[I.pc])
            for s in I.succ:
                o = st[s]
                if o is None:
                    st[s] = sout
                    changed = True
                else:
                    j = (o[0] | sout[0], o[1] & sout[1],
                         o[2] if o[2] == sout[2] else None,
                         o[3] if o[3] == sout[3] else None)
                    if j != o:
                        st[s] = j
                        changed = True
        if not changed:
            return {'pre_local': frozenset(CS_UNITS - viol),
                    'edges': edges, 'tails': tails, 'wild': wild}
    return {'pre_local': frozenset(), 'edges': edges, 'tails': tails, 'wild': True}


def _abi2_fixpoint(summ, nt_set, stats):
    """Greatest-fixpoint intersection of the callee preservation proofs over the NT call
    graph (plan 4.4 v2). PRE(G,u) holds iff G's local spill/restore proof holds AND every
    outgoing edge that can resume the caller continues to preserve u:
      - a direct call edge needs the callee's own proof (coinductive);
      - a tail transfer to an NT entry needs that function's proof;
      - a tail to a non-NT entry runs through the dispatcher/Tier-0 (no proof);
      - an unmodelled callee (icall, import, se_call, ijmp escape, missing summary) makes
        the caller's local proof worthless (wildcard for the whole function).
    Works uniformly for .pdata functions, --leaf-targets leaves and --data-code-pointers
    seeds: the proof input is the analysed body, never unwind info. Returns {addr: PRE}
    and counts how many functions preserve which units."""
    pre = {}
    rpred = defaultdict(set)
    for a, s in summ.items():
        pre[a] = frozenset() if (s['wild'] or any(t not in nt_set for t in s['tails'])) else s['pre_local']
        for t in s['edges'] | s['tails']:
            if t in summ:
                rpred[t].add(a)
    work = set(summ)
    while work:
        a = work.pop()
        s = summ[a]
        if s['wild'] or any(t not in nt_set for t in s['tails']):
            continue
        p = s['pre_local']
        for t in s['edges']:
            if t not in summ:  # callee without a summary (not eligible): unknown effects
                p = frozenset()
                break
            p &= pre[t]
            if not p:
                break
        for t in s['tails']:
            if t in summ:
                p &= pre[t]
        if p != pre[a]:
            pre[a] = p
            work |= rpred[a]
    stats['functions_with_summary'] = len(summ)
    stats['pre_nonempty'] = sum(1 for a in pre if pre[a])
    stats['pre_units'] = sum(len(v) for v in pre.values())
    return {a: pre[a] for a in summ}


# ----------------------------------------------------------------------------------------------
# Emission
# ----------------------------------------------------------------------------------------------
_SN_SUB = re.compile(r'\b(' + '|'.join(sorted(SN_NAMES, key=len, reverse=True)) + r')\(')


_LOOP_HEAD = re.compile(r'for\(unsigned j=0;j<(\d+);\+\+j\)')


def _unroll(t):
    """Textually unroll the constant-trip `for(unsigned j=0;j<N;++j)` lane loops of lift.py's vector
    statements (j becomes a literal), so every XMM access has a constant offset and the compiler can
    keep the register image in vector registers. Semantics unchanged (same statements, same order)."""
    out, i = [], 0
    while True:
        m = _LOOP_HEAD.search(t, i)
        if not m:
            out.append(t[i:])
            return ''.join(out)
        out.append(t[i:m.start()])
        n, k = int(m.group(1)), m.end()
        if n > 16:
            out.append(t[m.start():k])
            i = k
            continue
        if t[k] == '{':
            depth, e = 0, k
            while True:
                depth += t[e] == '{'
                depth -= t[e] == '}'
                e += 1
                if depth == 0:
                    break
            body = t[k:e]
        else:
            depth, e = 0, k
            while True:
                ch = t[e]
                depth += ch in '({['
                depth -= ch in ')}]'
                e += 1
                if ch == ';' and depth == 0:
                    break
            body = t[k:e]
        body = _unroll(body)
        out.append('{' + ''.join('{' + re.sub(r'\bj\b', f'{j}u', body) + '}' for j in range(n)) + '}')
        i = e


_LOGIC = re.compile(r'for\(unsigned j=0;j<16;\+\+j\)(c->xmm\[\d+\])\[j\]=\(uint8_t\)\((~?)(c->xmm\[\d+\])\[j\]([&|^])vb\[j\]\);')


# ---- --vector-fp: replace a whole per-lane se_fp_scalar loop of a packed SSE FP op by ONE guarded
# vector operation (helpers in VFP_GLUE). The lane loop itself stays as the exact fallback, so the
# emitted semantics can only get faster, never different: the helper returns 0 (-> fallback) unless
# no pending error + default MXCSR mode + (op-dependent) the vector commit condition holds for ALL
# lanes, which is exactly the union of the per-lane fast-path conditions of sn_fp_scalar.
_VFP_LANE_RE = re.compile(
    r'\{uint32_t m=c->mxcsr;for\(unsigned j=0;j<(?P<lanes>4|2);\+\+j\)\{a=se_lane\(va,j,(?P<sz>4|8)\);'
    r'(?P<b>b=se_lane\(vb,j,(?P<bsz>4|8)\);)?if\(se_fp_scalar\(c,(?P<kind>SE_FP_[A-Z0-9_]+),a,(?P<opb>b|0),&t\)\)'
    r'\{c->mxcsr=m;return c->error;\}se_setlane\((?P<dst>va|vb),j,(?P<dsz>4|8),t\);\}\}')
# kind -> (helper, expected shape (lanes, lane size, binary?, dst, dst lane size, operand-2 lane
# size)): a mismatch leaves the text untouched (fail-safe: today's lane-wise code is emitted).
_VFP_KINDS = {
    'SE_FP_ADD32': ('sn_vfp_add32', (4, 4, True, 'va', 4, 4)),
    'SE_FP_SUB32': ('sn_vfp_sub32', (4, 4, True, 'va', 4, 4)),
    'SE_FP_MUL32': ('sn_vfp_mul32', (4, 4, True, 'va', 4, 4)),
    'SE_FP_DIV32': ('sn_vfp_div32', (4, 4, True, 'va', 4, 4)),
    'SE_FP_ADD64': ('sn_vfp_add64', (2, 8, True, 'va', 8, 8)),
    'SE_FP_SUB64': ('sn_vfp_sub64', (2, 8, True, 'va', 8, 8)),
    'SE_FP_MUL64': ('sn_vfp_mul64', (2, 8, True, 'va', 8, 8)),
    'SE_FP_SQRT32': ('sn_vfp_sqrt32', (4, 4, False, 'vb', 4, 4)),
    'SE_FP_I32_F32': ('sn_vfp_i32f32', (4, 4, False, 'vb', 4, 4)),
    'SE_FP_F32_I32_ROUND': ('sn_vfp_f32i32rn', (4, 4, False, 'vb', 4, 4)),
    'SE_FP_F32_I32_TRUNC': ('sn_vfp_f32i32tr', (4, 4, False, 'vb', 4, 4)),
    'SE_FP_F64_F32': ('sn_vfp_f64f32', (2, 8, False, 'vb', 4, 4)),
    'SE_FP_F32_F64': ('sn_vfp_f32f64', (2, 4, False, 'vb', 8, 8)),
}


def _vector_fp(text, stats=None):
    """Rewrite packed-SSE per-lane loops into guarded vector calls (semantics-preserving)."""

    def rep(m):
        kind = m.group('kind')
        entry = _VFP_KINDS.get(kind)
        if entry is None:
            return m.group(0)
        helper, (lanes, sz, want_b, dst, dsz, bsz) = entry
        if (int(m.group('lanes')) != lanes or int(m.group('sz')) != sz or m.group('dst') != dst
                or int(m.group('dsz')) != dsz or (m.group('b') is not None) != want_b
                or (want_b and int(m.group('bsz')) != bsz) or m.group('opb') != ('b' if want_b else '0')):
            return m.group(0)  # unexpected shape: keep today's lane-wise emission
        if stats is not None:
            stats[helper] += 1
        body = ('{uint32_t m=c->mxcsr;for(unsigned j=0;j<' + str(lanes) + ';++j){a=se_lane(va,j,' + str(sz) + ');'
                + ('b=se_lane(vb,j,' + str(bsz) + ');' if want_b else '')
                + 'if(se_fp_scalar(c,' + kind + ',a,' + ('b' if want_b else '0')
                + ',&t)){c->mxcsr=m;return c->error;}se_setlane(' + dst + ',j,' + str(dsz) + ',t);}}')
        return '{if(!' + helper + '(c,va,vb))' + body + '}'

    return _VFP_LANE_RE.sub(rep, text)


# --vector-int: exact fast paths for the packed integer/permute/movmsk statements (helpers in
# VINT_GLUE). Every rewrite keeps the original statement as the else-fallback, mirroring the
# --vector-fp shape; integer helpers never decline, but the fallback documents/keeps the
# original semantics for the reader and for mutants.
_PERM_HEAD_RE = re.compile(
    r'^(?:/\*round21:se64-glm-simdint\*/)?memcpy\(va,c->xmm\[(\d+)\],16\);'
    r'(memcpy\(vb,c->xmm\[(\d+)\],16\);)?')
_PERM_COPY_RE = re.compile(r'memcpy\(c->xmm\[(\d+)\]\+(\d+),(va|vb)\+(\d+),(\d+)\);')
_PERM_BYTE_RE = re.compile(r'c->xmm\[(\d+)\]\[(\d+)u\]=(\d+)u<(?P<sh>\d+)\?va\[(\d+)u\+(?P=sh)\]:0;')

_VINT_BIN_RE = re.compile(
    r'^(?:/\*round21:se64-glm-simdint\*/)?memcpy\(va,c->xmm\[(\d+)\],16\);'
    r'memcpy\(vb,c->xmm\[(\d+)\],16\);(?P<blk>.*)memcpy\(c->xmm\[(\d+)\],va,16\);$')
_VINT_EL_RE = re.compile(
    r'\{sn_setlane\(va,(\d+)u,([1248]),sn_lane\(va,\1u,\2\)(?P<op>[+\-])sn_lane\(vb,\1u,\2\)\);\}')
_VINT_EQ_EL_RE = re.compile(
    r'\{sn_setlane\(va,(\d+)u,([1248]),sn_lane\(va,\1u,\2\)==sn_lane\(vb,\1u,\2\)\?UINT64_C\(0xffffffff\):0\);\}')
_VINT_MUL_EL_RE = re.compile(
    r'\{\{a=sn_lane\(va,(\d+)u,([1248])\);b=sn_lane\(vb,\1u,\2\);sn_setlane\(va,\1u,\2,'
    r'\(uint32_t\)\(\(uint64_t\)\(\(int64_t\)\(int32_t\)\(uint32_t\)a\*\(int64_t\)\(int32_t\)\(uint32_t\)b\)\)\);\}\}')
_VINT_GT_RE = re.compile(r'^memcpy\(vb,c->xmm\[(\d+)\],16\);(?P<blk>.*)$')
_VINT_GT_EL_RE = re.compile(
    r'\{\{a=sn_lane\(c->xmm\[(\d+)\],(\d+)u,([1248])\);b=sn_lane\(vb,\2u,\3\);'
    r'sn_setlane\(c->xmm\[\1\],\2u,\3,\(\(a\^UINT64_C\(0x(?P<bias>80|8000|80000000)\)\)'
    r'>\(b\^UINT64_C\(0x(?P=bias)\)\)\)\?UINT32_MAX:0\);\}\}')
_VINT_SH_EL_RE = re.compile(
    r'\{?sn_setlane\(c->xmm\[(\d+)\],(\d+)u,([1248]),(?P<expr>'
    r'sn_lane\(c->xmm\[\1\],\2u,\3\)<<(?P<sl>\d+)'
    r'|\(\(uint32_t\)sn_lane\(c->xmm\[\1\],\2u,\3\)\)>>(?P<sr>\d+)'
    r'\(uint32_t\)\(\(int32_t\)\(uint32_t\)sn_lane\(c->xmm\[\1\],\2u,\3\)>>\(?u?(?P<sa>\d+)'
    r')\);\}?')
_VINT_MSKPS_RE = re.compile(
    r'^sn_put\(c,(\d+),32,0,\(\(\(sn_lane\(c->xmm\[(\d+)\],0,4\)>>31\)<<0\)'
    r'\|\(\(sn_lane\(c->xmm\[\2\],1,4\)>>31\)<<1\)'
    r'\|\(\(sn_lane\(c->xmm\[\2\],2,4\)>>31\)<<2\)'
    r'\|\(\(sn_lane\(c->xmm\[\2\],3,4\)>>31\)<<3\)\)\);$')
_BIAS_W = {'80': 1, '8000': 2, '80000000': 4}


def _perm_rewrite(text, stats=None):
    """Constant byte-permute statements (memcpy runs / per-byte selects) -> one sn_vperm."""
    m = _PERM_HEAD_RE.match(text)
    if not m:
        return text
    a_reg = int(m.group(1))
    b_reg = int(m.group(3)) if m.group(3) else None
    rest = text[m.end():]
    prov = [None] * 16          # per dst byte: ('a',off) | ('b',off) | 'z' | None = keep dst
    dst_reg = None
    if rest.startswith(('{', 'c->xmm[')) and rest.rstrip('}').endswith(';'):
        inner = re.sub(r'[{}]', '', rest)
        if 'va[' in inner and _PERM_BYTE_RE.sub('', inner) == '':   # psrldq byte form
            for dreg, j, _c, _v, _j2 in _PERM_BYTE_RE.findall(inner):
                if dst_reg is None:
                    dst_reg = int(dreg)
                elif dst_reg != int(dreg):
                    return text
            for dreg, j, c, v, j2 in _PERM_BYTE_RE.findall(inner):
                j, c, v, j2 = int(j), int(c), int(v), int(j2)
                if j != c or j2 != j or int(dreg) != dst_reg:
                    return text
                sh = int(_PERM_BYTE_RE.search(inner).group('sh'))
                prov[j] = 'z' if j >= sh else ('a', j + sh)
            rest = ''           # fully consumed
    if rest:
        copies = _PERM_COPY_RE.findall(rest)
        if not copies or _PERM_COPY_RE.sub('', rest) != '':
            return text
        for dreg, doff, src, soff, ln in copies:
            if dst_reg is None:
                dst_reg = int(dreg)
            elif dst_reg != int(dreg):
                return text
            doff, soff, ln = int(doff), int(soff), int(ln)
            for k in range(ln):
                if not (0 <= doff + k < 16 and 0 <= soff + k < 16):
                    return text
                prov[doff + k] = ('a' if src == 'va' else 'b', soff + k)
    if dst_reg is None:
        return text
    uses_a = any(p == 'z' or (p and p[0] == 'a') for p in prov) if False else \
        any(p and p != 'z' and p[0] == 'a' for p in prov)
    uses_b = any(p and p != 'z' and p[0] == 'b' for p in prov)
    keep = prov.count(None)
    if keep and uses_a and uses_b:
        return text          # three distinct sources: not expressible with one table pair
    idx = []
    for j, p in enumerate(prov):
        if p is None:
            idx.append(j)          # keep-dst byte -> read from a, which IS the dst
        elif p == 'z':
            idx.append(32)
        elif keep:
            # keep mode: table a = the destination, table b = the ONE real source (va's
            # register when uses_a, else vb's), so every source byte - 'a' or 'b'
            # provenance - indexes table b. (skin1: indexing va bytes as 0..15 read the
            # DESTINATION: movlhps x0,x1 gave (x0.lo,x0.lo), movhlps (x0.hi,x0.hi) - the
            # CameraPosAdjust (x,y,x,y) that displaced every skinned mesh on device.)
            idx.append(16 + p[1])
        else:
            idx.append(p[1] if p[0] == 'a' else 16 + p[1])
    if keep:
        a_expr = 'c->xmm[%d]' % dst_reg
        b_expr = 'c->xmm[%d]' % (a_reg if uses_a else b_reg)
    else:
        if idx == list(range(16)):
            return text      # plain identity copy: the memcpys are already optimal
        a_expr = 'c->xmm[%d]' % a_reg
        b_expr = 'c->xmm[%d]' % (b_reg if b_reg is not None else a_reg)
    lit = '(const unsigned char[16]){' + ','.join(str(i) for i in idx) + '}'
    if stats is not None:
        stats['sn_vperm'] += 1
    # `text` here is the brace-stripped core: brace the fallback so the WHOLE lane
    # sequence is the if-body (unbraced, only its first memcpy would be conditional and
    # the remaining lane writes would run on the fast path from stale va/vb temps -
    # exactly the 2-row capsule divergence caught by the run-3 replay)
    return '{if(!sn_vperm(c->xmm[%d],%s,%s,%s)){%s}}' % (dst_reg, a_expr, b_expr, lit, text)


_VINT_MINMAX_RE = re.compile(
    r'^\{memcpy\(vb,c->xmm\[(\d+)\],16\);if\(se_minmaxps64\(c,c->xmm\[(\d+)\],vb,([01])\)\)'
    r'return c->error;\}$')
_VINT_CMPPS_RE = re.compile(
    r'^\{memcpy\(vb,c->xmm\[(\d+)\],16\);if\(se_cmpps64\(c,c->xmm\[(\d+)\],vb,([0-7]),([14])\)\)'
    r'return c->error;\}$')
_VINT_MSKPD_RE = re.compile(
    r'^\{se_put\(c,(\d+),32,0,se_movmskpd64\(c->xmm\[(\d+)\]\)\);\}$')


def _vector_int_slow(text, pc):
    """Fast-path entry for whole slow statements (publish -> helper -> reload). Returns
    (call_text, stats_key, needs_mode_borrow, commit_store) or None, where commit_store
    is the unit store that keeps C in sync when the helper commits: the staleness
    analysis clears the stale set at a slow statement (everything it touched is synced
    between L and C), and a committed fast path must maintain exactly that invariant or
    later fallback bodies read stale C->xmm/C->r operands (and later rel reloads would
    resurrect stale L values, e.g. a loop counter). MINPS/MAXPS/CMPPS/CMPSS register
    forms: the exact vector helper commits inside the NT frame; on decline the original
    sequence runs unchanged. MOVMSKPD: unconditional exact replacement."""
    m = _VINT_MINMAX_RE.match(text)
    if m:
        src, dst, ismin = int(m.group(1)), int(m.group(2)), m.group(3)
        return ('sn_vfp_minmax(c,L.xmm[%d],L.xmm[%d],%s)' % (dst, src, ismin),
                'sn_vfp_minmax' + ('32m' if ismin == '1' else '32M'), True,
                'memcpy(C->xmm[%d],L.xmm[%d],16);' % (dst, dst))
    m = _VINT_CMPPS_RE.match(text)
    if m:
        src, dst, pred, lanes = int(m.group(1)), int(m.group(2)), m.group(3), m.group(4)
        return ('sn_vfp_cmpps(c,L.xmm[%d],L.xmm[%d],%s,%s)' % (dst, src, pred, lanes),
                'sn_vfp_cmpps' + ('32' if lanes == '4' else '32s'), True,
                'memcpy(C->xmm[%d],L.xmm[%d],16);' % (dst, dst))
    m = _VINT_MSKPD_RE.match(text)
    if m:
        gpr, src = int(m.group(1)), int(m.group(2))
        return ('sn_vmskpd(c,%d,c->xmm[%d])' % (gpr, src), 'sn_vmsk:64', False,
                'C->r[%d]=L.r[%d];' % (gpr, gpr))
    return None


def _vint_group_ok(found, want_lane0_group):
    """found: list of regex tuples whose FIRST or second element is the lane index; require
    lanes exactly 0..N-1 in order."""
    if not found:
        return False
    for i, e in enumerate(found):
        if e[want_lane0_group] != str(i):
            return False
    return True


def _vint_wrap(text, call, stats, key):
    if stats is not None:
        stats[key] += 1
    if len(_brace_variants(text)) < 2:
        # firecolor1: the fallback must be ONE statement. PCMPGT* arrives unbraced
        # (`memcpy(vb,..);{lanes}`): unbraced, only the memcpy was conditional and the
        # lane block ALWAYS re-ran on the helper's mask with a stale vb -> garbage masks
        # whenever dst != src (device: every pcmpgtd/w/b under --vector-int).
        text = '{' + text + '}'
    return '{if(!' + call + ')' + text + '}'


def _brace_variants(text):
    """[outermost .. innermost]: repeatedly drop one outer brace pair while the inside stays
    balanced. The lifter wraps statement bodies in one, two or three outer pairs."""
    out = [text]
    t = text
    while len(t) > 2 and t[0] == '{' and t[-1] == '}':
        inner = t[1:-1]
        d = 0
        for ch in inner:
            d += (ch == '{') - (ch == '}')
            if d < 0:
                return out
        if d != 0:
            return out
        t = inner
        out.append(t)
    return out


def _vector_int(text, stats=None):
    """Rewrite packed-integer / permute / movmsk statements into guarded vector calls."""
    if not ('memcpy(va,c->xmm[' in text or 'memcpy(vb,c->xmm[' in text
            or 'sn_put(c,' in text or 'sn_setlane(c->xmm[' in text):
        return text
    for core in _brace_variants(text):
        r = _perm_rewrite(core, stats)
        if r != core:
            return r
        r = _vint_stmt(core, text, stats)
        if r != text:
            return r
    # shifts (in place, immediate count): one statement, all lanes, one op
    if 'sn_setlane' in text and 'va' not in text and 'vb' not in text:
        seps = re.findall(r'sn_setlane\(c->xmm\[(\d+)\],(\d+)u,([1248]),', text)
        if seps and len(set(s[0] for s in seps)) == 1 and len(set(s[2] for s in seps)) == 1 \
                and [s[1] for s in seps] == [str(i) for i in range(len(seps))] \
                and int(seps[0][2]) * len(seps) == 16:
            d_reg, W = int(seps[0][0]), int(seps[0][2])
            for pat, name in ((r'sn_lane\(c->xmm\[\d+\],\d+u,[1248]\)<<(\d+)', 'L'),
                              (r'\(\(uint32_t\)sn_lane\(c->xmm\[\d+\],\d+u,[1248]\)\)>>(\d+)', 'R'),
                              (r'\(uint32_t\)\(\(int32_t\)\(uint32_t\)sn_lane\(c->xmm\[\d+\],\d+u,[1248]\)>>u?(\d+)', 'A')):
                vals = re.findall(pat, text)
                if len(vals) == len(seps) and len(set(vals)) == 1:
                    imm = int(vals[0])
                    if imm < W * 8:
                        call = ("sn_vint(c->xmm[%d],c->xmm[%d],c->xmm[%d],'%s',%d,%d)"
                                % (d_reg, d_reg, d_reg, name, W * 8, imm))
                        return _vint_wrap(text, call, stats, 'sn_vint:' + name + str(W * 8))
    return text


def _vint_stmt(core, text, stats):
    """Anchored statement matchers on one brace-stripped variant; returns a rewritten statement
    or `text` unchanged."""
    # lane loops with va/vb staging: add/sub (also via the round21 comment), eq, pmulld. The
    # lifter emits the element run inside one extra brace pair; one optional strip, then the
    # family regex must consume the whole block (no stray statements).
    m = _VINT_BIN_RE.match(core)
    if m:
        a_reg, b_reg, d_reg = int(m.group(1)), int(m.group(2)), int(m.group(4))
        blk = m.group('blk')
        if blk.startswith('{') and blk.endswith('}'):
            blk = blk[1:-1]
        for el_re, fixed in ((_VINT_EL_RE, None), (_VINT_EQ_EL_RE, 'e'), (_VINT_MUL_EL_RE, '*')):
            found = el_re.findall(blk)
            if found and el_re.sub('', blk) == '' and _vint_group_ok(found, 0):
                W = int(found[0][1])
                op = fixed if fixed else found[0][2]
                if len(found) * W == 16 and d_reg == a_reg:
                    call = ("sn_vint(c->xmm[%d],c->xmm[%d],c->xmm[%d],'%s',%d,0)"
                            % (d_reg, a_reg, b_reg, op, W * 8))
                    return _vint_wrap(text, call, stats, 'sn_vint:' + op + str(W * 8))
    # signed gt (in place, xor-bias compare)
    m = _VINT_GT_RE.match(core)
    if m:
        blk = m.group('blk')
        if blk.startswith('{') and blk.endswith('}'):
            blk = blk[1:-1]
        found = _VINT_GT_EL_RE.findall(blk)
        if found and _VINT_GT_EL_RE.sub('', blk) == '' and _vint_group_ok(found, 1):
            b_reg = int(m.group(1))
            d_reg, W = int(found[0][0]), int(found[0][2])
            if len(found) * W == 16 and _BIAS_W[found[0][3]] == W:
                call = ("sn_vint(c->xmm[%d],c->xmm[%d],c->xmm[%d],'g',%d,0)"
                        % (d_reg, d_reg, b_reg, W * 8))
                return _vint_wrap(text, call, stats, 'sn_vint:g' + str(W * 8))
    # movmskps (fast statement form)
    m = _VINT_MSKPS_RE.match(core)
    if m:
        gpr, src = int(m.group(1)), int(m.group(2))
        if stats is not None:
            stats['sn_vmsk:32'] += 1
        return '{sn_put(c,%d,32,0,sn_vmsk(c->xmm[%d],4));}' % (gpr, src)
    return text


def _logic(text):

    def rep(m):
        if m.group(1) != m.group(3):
            return m.group(0)
        return f"sn_vlogic({m.group(1)},vb,{1 if m.group(2) else 0},'{m.group(4)}');"
    return _LOGIC.sub(rep, text)


def _fast_text(text, pc):
    body = _logic(text)
    if G.get('vector_fp'):
        body = _vector_fp(body, G.get('vfp_stats'))
    t = _SN_SUB.sub(lambda m: 'sn_' + m.group(1)[3:] + '(', _unroll(body))
    # --vector-int matches the lane-unrolled sn_-form, i.e. the text after _unroll + _SN_SUB
    # (the lift emits lane loops with se_setlane/se_lane); the guarded fallback contains no
    # `return`, so the eligibility scan below still sees the original statement set
    if G.get('vector_int'):
        t = _vector_int(t, G.get('vint_stats'))
    t = re.sub(r'c->mxcsr\|=[^;]*;', '', t)  # MXCSR sticky status is not maintained by NT (plan 4.8)
    t = t.replace('return c->error=SE_ALIGNMENT;', f'return nt_stop64(C,UINT64_C(0x{pc:x}),SE_ALIGNMENT);')
    t = t.replace('return c->error=SE_MEMORY;', f'return nt_stop64(C,UINT64_C(0x{pc:x}),SE_MEMORY);')
    t = t.replace('return c->error=SE_TRAP;', f'return nt_stop64(C,UINT64_C(0x{pc:x}),SE_TRAP);')
    t = t.replace('{c->error=SE_MEMORY;return c->error;}', f'return nt_stop64(C,UINT64_C(0x{pc:x}),SE_MEMORY);')
    t = t.replace('return c->error;', f'return nt_stop64(C,UINT64_C(0x{pc:x}),c->error);')
    if 'return c->error' in t or re.search(r'\breturn\b(?! nt_stop64)', t):
        raise Ineligible('unrecognised return in fast statement')
    return t


def _unit_store(u):
    if u < NGPR:
        return f'C->r[{u}]=L.r[{u}];'
    if u < MX:
        return f'memcpy(C->xmm[{u - XBASE}],L.xmm[{u - XBASE}],16);'
    if u == MX:
        return 'C->mxcsr=L.mxcsr;'
    return ''


def _unit_load(u):
    if u < NGPR:
        return f'L.r[{u}]=C->r[{u}];'
    if u < MX:
        return f'memcpy(L.xmm[{u - XBASE}],C->xmm[{u - XBASE}],16);'
    if u == MX:
        return 'L.mxcsr=C->mxcsr;'
    return 'L.gs_base=C->gs_base;'


def _pub(units):
    return ''.join(_unit_store(u) for u in sorted(units) if u != GS)


def _rel(units):
    return ''.join(_unit_load(u) for u in sorted(units) if u != GS)


def _poll(fn, pc, target):
    """Scheduler poll before a back-edge (target <= pc): k = instructions inside [target, pc]."""
    if target > pc:
        return ''
    k = max(1, sum(1 for p in fn.instructions if target <= p <= pc))
    return f'if(NT_UNLIKELY(nt_poll64(C,{k}u)))return C->error?C->error:SE_TARGET;'


def nt_name(addr):
    return f'nt_{addr:x}'


def _imp_tail64(idx, pc, thunk, pub):
    """Import TAIL call ladder (R21 par6): `jmp rel32` to an import stub or `jmp [rip+IAT]`.
    No push - the guest return address is already in place, so the body's se_crt_return pops
    IT into C->rip and the activation ends exactly like the ret emission (return 0, C->rip
    set). t (a declared local) snapshots the return address first; a body that returns
    anywhere else violates the DIRECT contract (cannot raise/unwind/callback) and stops.
    Tier 1 turn-free, Tier 2 under the legacy turn, NULL = the unchanged tail dispatch."""
    return ('{t=sn_load(c,L.r[4],8);{SeImpFn64 imp=se64_nt_import64(%su);if(NT_LIKELY(imp!=0)){'
            + pub + 'C->rip=%s;rc=imp(C);' +
              _ntck3('t') + '{if(!rc&&!C->error)C->error=SE_TARGET;'
              'return rc?rc:nt_error64(C,t);}return 0;}}'
              'SeImpFn64 tf=se64_nt_import_turn64(%su);if(NT_LIKELY(tf!=0)){'
            + pub + 'C->rip=%s;rc=se64_nt_import_turn_call64(C,tf);' +
              _ntck3('t') + '{if(!rc&&!C->error)C->error=SE_TARGET;'
              'return rc?rc:nt_error64(C,t);}return 0;}'
            + pub + 'C->rip=%s;return nt_tail_dispatch64(C,%s,rsp0);}') % (idx, pc, idx, pc, pc, thunk)


def _import_chain(I, pc, pub, tn):
    """The unchanged direct-import tier chain (se64_nt_import64 / _turn64 / se_call), verbatim."""
    from lift import constant
    idx, thunk = I.imp
    return (f'{{SeImpFn64 imp=se64_nt_import64({idx}u);if(NT_LIKELY(imp!=0)){{'
            f'L.r[4]-=8;sn_store(c,L.r[4],{tn},8);' + _pub(pub) +
            f'C->rip={constant(pc)};rc=imp(C);' +
            _ntck3(tn) + '{if(!rc&&!C->error)C->error=SE_TARGET;'
            f'return rc?rc:nt_error64(C,{tn});}}}}else{{SeImpFn64 tf=se64_nt_import_turn64({idx}u);'
            f'if(NT_LIKELY(tf!=0)){{L.r[4]-=8;sn_store(c,L.r[4],{tn},8);' + _pub(pub) +
            f'C->rip={constant(pc)};rc=se64_nt_import_turn_call64(C,tf);' +
            _ntck3(tn) + '{if(!rc&&!C->error)C->error=SE_TARGET;'
            f'return rc?rc:nt_error64(C,{tn});}}}}else{{' + _pub(pub) +
            f'C->rip={constant(pc)};rc=se_call(C,{constant(thunk)},{tn});'
            f'if(NT_UNLIKELY(rc|C->error))return rc?rc:nt_error64(C,{tn});}}}}}}')


INLINE_KINDS = ('fast', 'jcc', 'jmp', 'ret', 'trap')


def inline_leaf_summary(fn, order, live_in, budget):
    """--inline-leaves eligibility of an analysed NT function (None = not inlinable).
    Rule (conservative, every clause checkable on the analysed order):
      * size <= budget guest instructions
      * every instruction is a FAST statement (no C publish/observation, no helper that
        touches SeCpu outside the locals), a local jcc/jmp, a ret or a trap: no call, icall,
        import, tail, jcc_tail, indirect jmp, slow statement - i.e. no transfer that could
        observe C, unwind, raise, call back or leave the body except through `ret`
      * at least one ret; no reference to the activation's rsp0 (only tails use it)
    The callee's own observation points are then only nt_stop64 stops and back-edge polls,
    both terminal and both documented as "registers not published" - inlining keeps their
    C->rip / error / return code. Recursion is impossible (no calls)."""
    if len(order) > budget:
        return None
    mw, nret = set(), 0
    for I in order:
        if I.kind not in INLINE_KINDS:
            return None
        if I.kind == 'ret':
            nret += 1
        if I.kind == 'fast' and 'rsp0' in I.text:
            return None
        mw |= I.maywrite
    if not nret:
        return None
    mw.add(4)
    return {'use': frozenset(live_in) | frozenset(mw), 'maywrite': frozenset(mw) - {GS}, 'n': len(order)}


def _inline_body(site, nxt, cont, cfn, corder, pub):
    """C text of an inlined NT leaf at call site `site` (resume address nxt). Labels are
    renamed LI<site>_<pc>; the leaf runs on the caller's locals; every `ret` pops the guest
    return slot and compares it with the pushed resume address: equal -> continue at the
    caller's next instruction (cont), different (the callee overwrote its return slot or
    moved RSP) -> publish the exact state a real call would have left in C and take the
    nt_bubble64 route of the out-of-line call site (C->rip = popped value, SE_TAIL_PENDING).
    Flags are NOT published there, exactly like the out-of-line protocol (neither the NT
    call site nor the NT ret publishes L.flags; flags are dead across a call by the
    eligibility rule 'flags live after call'). Publishing them would make every flag bit of
    the leaf live on the cold path and force the lazy flag materialisation on the hot path
    (nt_bench64 call6: 26 ARM per inlined call with the publish vs. the fix)."""
    from lift import constant, CONDS
    pre = f'LI{site:x}_'
    rn = lambda txt: re.sub(r'goto L_([0-9a-f]+);', lambda m: f'goto {pre}{m.group(1)};', txt)
    out = [f'L.r[4]-=8;sn_store(c,L.r[4],{constant(nxt)},8);goto {pre}{cfn.address:x};']
    for I in corder:
        pc, ins = I.pc, I.ins
        n_ = pc + ins.size
        out.append(f'{pre}{pc:x}:;')
        k = I.kind
        if k == 'fast':
            out.append('{' + rn(_fast_text(I.text, pc)) + '}')
            if n_ in I.succ:
                out.append(f'goto {pre}{n_:x};')
        elif k == 'jmp':
            out.append(_poll(cfn, pc, I.target) + f'goto {pre}{I.target:x};')
        elif k == 'jcc':
            n = _mnemonic(ins)
            poll = _poll(cfn, pc, I.target)
            if poll:
                out.append(f'if(sn_cond(c,{CONDS[n[1:]]})){{{poll}goto {pre}{I.target:x};}}')
            else:
                out.append(f'if(sn_cond(c,{CONDS[n[1:]]}))goto {pre}{I.target:x};')
            if n_ in I.succ:
                out.append(f'goto {pre}{n_:x};')
        elif k == 'ret':
            out.append(f't=sn_load(c,L.r[4],8);L.r[4]+=8;if(NT_UNLIKELY(t!={constant(nxt)})){{'
                       + _pub(pub) + f'C->rip=t;return nt_bubble64(C,0,{constant(nxt)});}}' + cont)
        elif k == 'trap':
            out.append(f'return nt_stop64(C,UINT64_C(0x{pc:x}),SE_TRAP);')
        else:
            raise Ineligible('inline kind ' + k)
    return ''.join(out)


def emit(fn, order, live_in, nt_set, inl_bodies=None):
    """C text of one NT function. nt_set: entries that have an NT function (direct binding)."""
    from lift import constant, CONDS
    lines = [f'NT_FN int {nt_name(fn.address)}(SeCpu *C){{',
             'SeNt L;memset(&L,0,sizeof L);SeNt *const c=&L;uint64_t a=0,b=0,t=0;uint8_t va[16]={0},vb[16]={0};int rc=0;',
             '(void)a;(void)b;(void)t;(void)va;(void)vb;(void)rc;(void)c;',
             'L.C=C;L.flags=C->flags;L.step_limit=UINT64_MAX;const uint64_t rsp0=C->r[4];(void)rsp0;']
    lines.append(''.join(_unit_load(u) for u in sorted(live_in)))
    lines.append(f'goto L_{fn.address:x};')
    callees = set()
    for I in order:
        pc, ins = I.pc, I.ins
        pub, lout, sin, skpP, skpR = I.extras
        nxt = pc + ins.size
        lines.append(f'L_{pc:x}:;')
        k = I.kind
        if k == 'fast':
            lines.append('{' + _fast_text(I.text, pc) + '}')
            if nxt in I.succ:
                lines.append(f'goto L_{nxt:x};')
        elif k == 'slow':
            body = I.text
            fast = _vector_int_slow(I.text, pc) if G.get('vector_int') else None
            if fast is not None:
                # the whole publish -> helper -> reload sequence runs only when the exact
                # vector helper declines; on commit the helper already wrote L.xmm[D] (or
                # the movmsk result straight into the local GPR slot). FP helpers read the
                # mode through L; MXCSR is not live-in for functions that never touch it
                # (L.mxcsr would read 0 and every guard would decline), so the live mode is
                # borrowed from C and L.mxcsr restored untouched afterwards - sticky bits a
                # fast helper charged into L (vector-fp contract) survive for the publish.
                if fast[1] and G.get('vint_stats') is not None:
                    G['vint_stats'][fast[1]] += 1
                # vecbug1: the helper reads its XMM operands from L, but a slow statement does
                # not make its uses live in L (it reads C after the publish), so an operand that
                # is not stale here may hold an OLD local copy: e.g. `maxps xmm1,[mem]` (slow,
                # writes C->xmm1, no reload because the next use is slow) then `minps xmm1,xmm4`
                # committed the min of the PRE-max xmm1 (clamp lower bound lost; Havok
                # 0x140bef862, device LOAD crash). Non-stale units are authoritative in C:
                # refresh exactly those operands into L before the helper.
                ops = sorted(set(int(x) for x in re.findall(r'(?:L\.|c->)xmm\[(\d+)\]', fast[0])))
                refresh = ''.join(_unit_load(XBASE + x) for x in ops if XBASE + x not in pub)
                if refresh:
                    lines.append(refresh)
                if fast[2]:
                    lines.append('{uint32_t sn_vmx=c->mxcsr;c->mxcsr=C->mxcsr;'
                                 f'int sn_vok={fast[0]};c->mxcsr=sn_vmx;'
                                 'if(NT_UNLIKELY(!sn_vok)){')
                else:
                    lines.append(f'{{if(!{fast[0]}){{')
                lines.append(_pub(pub) + 'C->flags=L.flags;')
                lines.append(f'C->rip={constant(pc)};' + '{SeCpu *const c=C;' + body + '}')
                lines.append(f'if(NT_UNLIKELY(C->error))return nt_error64(C,{constant(pc)});')
                lines.append(_rel(lout) + 'L.flags=C->flags;')
                # committed fast path: publish the stale set plus the destination so the
                # post-slow-statement invariant "C is fresh for every unit this function
                # has touched" survives; L already holds the committed value
                # ...AND the reload half of the slow statement: lout holds the units whose C copy is
                # authoritative after this statement (e.g. RSP after an earlier NT->NT call, whose
                # ret only updated C->r[4]); skipping it left L.r[4] 8 bytes off and the next
                # MOVAPS [rsp+..] alignment check stopped (Odin arm O4, nt_140a8c0b0, root fix).
                # The commit store published the destination first, so reloading it is a no-op.
                lines.append('}else{' + _pub(pub) + 'C->flags=L.flags;' + fast[3]
                             + _rel(lout) + 'L.flags=C->flags;' + '}}')
            else:
                lines.append(_pub(pub) + 'C->flags=L.flags;')
                lines.append(f'C->rip={constant(pc)};' + '{SeCpu *const c=C;' + body + '}')
                lines.append(f'if(NT_UNLIKELY(C->error))return nt_error64(C,{constant(pc)});')
                lines.append(_rel(lout) + 'L.flags=C->flags;')
            if nxt in I.succ:
                lines.append(f'goto L_{nxt:x};')
        elif k == 'jmp':
            lines.append(_poll(fn, pc, I.target) + f'goto L_{I.target:x};')
        elif k == 'jcc':
            n = _mnemonic(ins)
            poll = _poll(fn, pc, I.target)
            if poll:
                lines.append(f'if(sn_cond(c,{CONDS[n[1:]]})){{{poll}goto L_{I.target:x};}}')
            else:
                lines.append(f'if(sn_cond(c,{CONDS[n[1:]]}))goto L_{I.target:x};')
            if nxt in I.succ:
                lines.append(f'goto L_{nxt:x};')
        elif k in ('tail', 'jcc_tail'):
            n = _mnemonic(ins)
            tgt = I.target
            if I.imp is not None and k == 'tail':
                idx, thunk = I.imp
                lines.append(_imp_tail64('%d' % idx, constant(pc), constant(thunk), _pub(pub)))
            else:
                if tgt in nt_set:
                    callees.add(tgt)
                    xfer = f'NT_MUSTTAIL return {nt_name(tgt)}(C);'
                else:
                    xfer = f'C->rip={constant(pc)};return nt_tail_dispatch64(C,{constant(tgt)},rsp0);'
                if k == 'tail':
                    lines.append(_pub(pub) + xfer)
                else:
                    lines.append(f'if(sn_cond(c,{CONDS[n[1:]]})){{' + _pub(pub) + xfer + '}')
                    if nxt in I.succ:
                        lines.append(f'goto L_{nxt:x};')
        elif k == 'ijmp':
            from capstone import x86
            if I.imp is not None:
                idx, thunk = I.imp
                lines.append(_imp_tail64('%d' % idx, constant(pc), constant(thunk), _pub(pub)))
            else:
                val = fn.value(ins, ins.operands[0])
                val = _SN_SUB.sub(lambda m: 'sn_' + m.group(1)[3:] + '(', val)
                cases = ''.join(f'case {constant(p)}:goto L_{p:x};' for p in fn.local_indirect_targets.get(pc, ())
                                if p in fn.instructions)
                # --itail-fast (arm N3s census: `jmp reg`/`jmp [mem]` tails left NT through the dispatcher under the
                # turn even when the target is an NT entry): an NT entry target is entered exactly like a static tail
                # to an NT entry (publish, musttail); anything else keeps the dispatcher route. Default OFF = identical.
                fast = ('{SeNtFn64 nf=nt_lookup_fast64(t);if(NT_LIKELY(nf!=0)){' + _pub(pub) + 'NT_MUSTTAIL return nf(C);}}'
                        if G.get('itail_fast') else '')
                # --bridge-direct: a bridge-thunk-bank tail is served by the same ONE driver entry with
                # the static-tail protocol (the activation's return prediction, rsp0+8); not served =
                # the unchanged nt_tail_dispatch64. Default OFF emits the old line byte-identically.
                brtail = ''
                if G.get('bridge_direct'):
                    brtail = (f'if(NT_UNLIKELY(se64_nt_bridge_range64(t))){{int brc;' + _pub(pub) +
                              f'if(NT_LIKELY(se64_nt_bridge_try64(C,t,0,rsp0,&brc)))return brc;}}')
                lines.append(f't={val};switch(t){{{cases}default:' + fast + brtail + _pub(pub) + f'C->rip={constant(pc)};return nt_tail_dispatch64(C,t,rsp0);}}')
        elif k == 'ret':
            lines.append('t=sn_load(c,L.r[4],8);L.r[4]+=8;' + _pub(pub) + 'C->rip=t;return 0;')
        elif k == 'trap':
            lines.append(f'return nt_stop64(C,UINT64_C(0x{pc:x}),SE_TRAP);')
        elif k == 'inl':
            cfn, corder = inl_bodies[I.target]
            cont = f'goto L_{nxt:x};' if nxt in I.succ else f'return nt_stop64(C,{constant(nxt)},SE_TARGET);'
            lines.append(_inline_body(pc, nxt, cont, cfn, corder, pub))
        elif k in ('call', 'icall'):
            reload = _rel(lout)
            if k == 'call' and I.target in nt_set:
                callees.add(I.target)
                if skpR:
                    # ABI v2 (plan 4.4): the callee provably preserves these callee-saved
                    # units (PRE proof over its whole reachable subgraph), so the local in
                    # L stays authoritative: the after-call reload is a dead move and is
                    # skipped. The publish before the call and the cold bubble path stay
                    # exactly v1 - C must hold the exact guest state at every Tier-0 /
                    # deopt / exception observation point, and a deeper observation point
                    # cannot see the caller's L (see the analyse() v2 note).
                    lines.append(f'L.r[4]-=8;sn_store(c,L.r[4],{constant(nxt)},8);' + _pub(pub) +
                                 f'rc={nt_name(I.target)}(C);' +
                                 _ntck(constant(nxt)) + f'return nt_bubble64(C,rc,{constant(nxt)});' + _rel(lout - skpR))
                else:
                    lines.append(f'L.r[4]-=8;sn_store(c,L.r[4],{constant(nxt)},8);' + _pub(pub) +
                                 f'rc={nt_name(I.target)}(C);' +
                                 _ntck(constant(nxt)) + f'return nt_bubble64(C,rc,{constant(nxt)});' + reload)
            elif I.imp is not None and k in ('call', 'icall'):
                # direct import (--direct-imports): the driver's se_imp_<thunk> for the exact
                # case body, once it handed its table to this library (se64_nt_set_imports64).
                # Tier 1 = SE_IMP_TURNFREE64 (phase 5.2): parallel NT calls it with NO turn
                # (pure/internally-locked import, wrapper guards made parallel-aware); serial NT
                # calls it directly as before. Tier 2 = direct but not turn-free: under the
                # legacy turn (se64_nt_import_turn_call64; no-op hooks in serial mode = plain
                # call, the call-out nesting stays balanced in parallel mode). NULL (no table /
                # entry not direct / older driver) = se_call, unchanged. The import body is the
                # exact dispatch case: it expects the guest return address pushed (se_call does
                # that for the fallback) and pops it into C->rip itself; a body that leaves
                # C->rip elsewhere is SE_TARGET exactly like se_call's check.
                # R21 par6: k == 'call' reaches here for `call rel32` to an import stub -
                # stack-identical to the icall form (the stub only jumps through the slot).
                redist = G.get('redist') or {}
                tn = constant(nxt)
                if redist.get(I.imp[1]) in ('pure_reg', 'pure_const'):
                    # --redist-nt: this thunk's pinned redist implementation is PROVEN pure
                    # (redist_purity64.py: leaf, no calls, no writable image data/IAT/TLS,
                    # memory only via caller registers or read-only image constants), so the
                    # import call becomes an NT->NT call with NO turn - tier 0, in front of the
                    # driver-table chain. A dropped row (impl not eligible after all) or an
                    # unmapped image (pure_const rows read read-only image constants at raw
                    # guest addresses) makes se64_nt_redist_import64 return 0 and the unchanged
                    # chain below runs exactly as before.
                    lines.append(f'{{SeNtFn64 rf=se64_nt_redist_import64(C,UINT64_C({I.imp[1]:#x}));'
                                 f'if(NT_LIKELY(rf!=0)){{'
                                 f'L.r[4]-=8;sn_store(c,L.r[4],{tn},8);' + _pub(pub) +
                                 f'C->rip={constant(pc)};rc=rf(C);' +
                                 _ntck3(tn) + '{if(!rc&&!C->error)C->error=SE_TARGET;'
                                 f'return rc?rc:nt_error64(C,{tn});}}}}else{{' +
                                 _import_chain(I, pc, pub, tn) + f'}}}}{reload}')
                else:
                    lines.append(_import_chain(I, pc, pub, tn) + reload)
            else:
                if k == 'call':
                    tv = constant(I.target)
                else:
                    tv = _SN_SUB.sub(lambda m: 'sn_' + m.group(1)[3:] + '(', fn.value(ins, ins.operands[0]))
                if k == 'icall':
                    # plan 4.5: an NT entry as indirect target is called directly (the NT->NT protocol: push,
                    # call, resume check); anything else keeps the exact se_call/dispatch route. With
                    # --redist-nt a redist import thunk loaded into a register resolves the same way as the
                    # direct-import site above (pure rows only; 0 keeps se_call).
                    tn = constant(nxt)
                    rtier = ''
                    if G.get('redist'):
                        rtier = (f'{{SeNtFn64 rf=se64_nt_redist_import64(C,t);if(NT_LIKELY(rf!=0)){{'
                                 f'L.r[4]-=8;sn_store(c,L.r[4],{tn},8);' + _pub(pub) +
                                 f'rc=rf(C);' + _ntck(tn) + f'return nt_bubble64(C,rc,{tn});}}else{{')
                    rtail = ('}}' if rtier else '') + '}}'
                    # --bridge-direct (arm N3x nttarget census): a bridge-thunk-bank target is served by
                    # ONE driver entry with the dispatcher's bridge route semantics (the d3dtf '2b'
                    # gate+route); "not served" falls back to the exact se_call chain below. C->rip is
                    # set to the transferring instruction FIRST (the cosite census, nt_error64 and the
                    # bridge's own diagnostics read it, exactly like the se_call site does). Default
                    # OFF emits the unchanged chain byte-identically.
                    bridge = f'rc=se_call(C,t,{tn});'
                    if G.get('bridge_direct'):
                        bridge = (f'{{int brc;const int served=NT_UNLIKELY(se64_nt_bridge_range64(t))?'
                                  f'se64_nt_bridge_try64(C,t,{tn},0,&brc):0;'
                                  f'rc=NT_LIKELY(served)?brc:se_call(C,t,{tn});}}')
                    lines.append(f't={tv};{{SeNtFn64 nf=nt_lookup_fast64(t);if(NT_LIKELY(nf!=0)){{'
                                 f'L.r[4]-=8;sn_store(c,L.r[4],{tn},8);' + _pub(pub) +
                                 f'rc=nf(C);' + _ntck(tn) + f'return nt_bubble64(C,rc,{tn});}}else{{' +
                                 rtier +
                                 _pub(pub) + f'C->rip={constant(pc)};' + bridge +
                                 f'if(NT_UNLIKELY(rc|C->error))return rc?rc:nt_error64(C,{tn});' +
                                 rtail + reload)
                else:
                    lines.append(f't={tv};' + _pub(pub) + f'C->rip={constant(pc)};rc=se_call(C,t,{constant(nxt)});'
                                 f'if(NT_UNLIKELY(rc|C->error))return rc?rc:nt_error64(C,{constant(nxt)});' + reload)
            if nxt in I.succ:
                lines.append(f'goto L_{nxt:x};')
            else:
                lines.append(f'return nt_stop64(C,{constant(nxt)},SE_TARGET);')
        else:
            raise Ineligible('kind ' + k)
    lines.append('}')
    return '\n'.join(lines), callees


# ----------------------------------------------------------------------------------------------
# Driver
# ----------------------------------------------------------------------------------------------

_GPR_ALIAS64 = {'ax': 'rax', 'cx': 'rcx', 'dx': 'rdx', 'bx': 'rbx', 'sp': 'rsp', 'bp': 'rbp',
                'si': 'rsi', 'di': 'rdi', 'al': 'rax', 'cl': 'rcx', 'dl': 'rdx', 'bl': 'rbx',
                'spl': 'rsp', 'bpl': 'rbp', 'sil': 'rsi', 'dil': 'rdi',
                'ah': 'rax', 'ch': 'rcx', 'dh': 'rdx', 'bh': 'rbx'}


def _to64(n):
    """canonical 64-bit GPR name of a capstone register name (edx/dx/dl -> rdx, r10d -> r10)."""
    if n in _GPR_ALIAS64:
        return _GPR_ALIAS64[n]
    if n.startswith('e') and n[1:] in _GPR_ALIAS64:
        return _GPR_ALIAS64[n[1:]]
    if n.startswith('r') and n[1:-1].isdigit() and n[-1] in 'dwb':
        return n[:-1]
    return n


def _heuristic_switch_targets(image, fn):
    """--switch-heuristic (arm N3y census): MSVC RVA jump tables the strict whole-image proof does not admit.
    Shape (instruction order): `mov r32,[rB+rI*4+disp]` -> `add rR,rB` -> `jmp rR` (rR = the 64-bit form of the
    load destination), table = image base + disp, entries = 32-bit RVAs; count from a preceding `cmp rI,imm` (+1),
    else read while entries land in executable code (cap 256). Exactness does NOT depend on the table: a listed
    target only becomes `case X: goto L_X` (what the jmp does at run time); a missing target takes the unchanged
    default path; a wrong target is a dead case. Returns {site: [targets]}.

    --switch-relax (arm O1 census, worker se64-glm-ntresid1): MSVC also emits the RVA table
    load and the base add SEPARATED by a bounded run of non-clobbering filler (e.g. the
    default-path index copy `mov eax,r8d` between `mov ecx,[rdx+r8*4+disp]` and `add rcx,rdx`
    at 0x140fdfdb2..0x140fdfdc0). The strict two-instruction shape misses that switch; the
    whole record-dispatch hot body of the merged fragment then has no NT labels and every
    computed jump tail-dispatches into Tier-0. With the flag the scan walks back over up to
    three instructions that do not WRITE the add destination or the base register. The found
    sites are recorded in G['switch_relax_found'][site] = filler count (consumed by
    build_function's retry ladder and the report). OFF keeps the exact scan (byte-identical).

    --switch-lea-base (arm O1 census, worker se64-glm-ntresid2): the TWO-LEVEL MSVC
    dispatcher whose RVA load CLOBBERS ITS OWN BASE REGISTER (the 32-bit destination is
    the base the address used), so the base is re-derived by a rip-relative LEA of the
    image base between the load and the add - the exact shape of the only weighted
    default-only switch residual of full24 (0x140b76443..0x140b76454, 85.5k dispatches/min
    on the O1 census):
        movzx eax, byte ptr [rcx+rdx+0xb771c8]     ; index table (any producer is fine)
        mov    ecx, dword ptr [rcx+rax*4+0xb7713c] ; RVA load, base rcx == its own dest
        lea    rax, [rip - 0xb76451]               ; == image base (a STATIC fact)
        add    rcx, rax
        jmp    rcx
    The strict rule requires the load's base register to BE the add's base register; here
    the load destroyed it. With the flag, when the strict/relaxed shape fails, the scan
    accepts a `lea rB,[rip+K]` whose effective address IS the image base (so rB is PROVEN
    at the add) plus an RVA load with ANY base register further back (bounded non-clobbering
    gaps on both sides). The load base stays an assumption exactly like the strict rule's
    "rB holds the image base" - and is validated the same way: every table entry must land
    in executable code or the site is dropped. Sites are published into the same soft-site
    ladder as the relaxed ones. OFF keeps the exact scan (byte-identical)."""
    from capstone import x86
    relax = bool(G.get('switch_relax'))
    lea_base = bool(G.get('switch_lea_base'))
    relax_found = {}   # this call's relaxed sites (site -> filler count); published as
    # G['switch_relax_last'] for build_function's retry ladder; G['switch_relax_stats']
    # accumulates the whole-run totals for the report.
    lea_found = {}     # this call's --switch-lea-base sites; published with the relaxed
    # ones as G['switch_soft_last'] (the same drop-on-failure ladder).
    out = {}
    pcs = sorted(fn.instructions)
    idx = {pc: i for i, pc in enumerate(pcs)}
    for pc in pcs:
        ins = fn.instructions[pc]
        if ins.mnemonic != 'jmp' or not ins.operands or ins.operands[0].type != x86.X86_OP_REG:
            continue
        i = idx[pc]
        if i < 2:
            continue
        add, ld = fn.instructions[pcs[i - 1]], fn.instructions[pcs[i - 2]]
        rr = ins.operands[0].reg
        if add.mnemonic != 'add' or len(add.operands) != 2 or add.operands[0].type != x86.X86_OP_REG \
                or add.operands[0].reg != rr or add.operands[1].type != x86.X86_OP_REG:
            continue
        rb = add.operands[1].reg

        def _rva_load(cand):
            if cand.mnemonic not in ('mov', 'movsxd') or len(cand.operands) != 2 \
                    or cand.operands[1].type != x86.X86_OP_MEM:
                return None
            m2 = cand.operands[1].mem
            if m2.base != rb or m2.index == 0 or m2.scale != 4 or cand.operands[1].size != 4:
                return None
            return m2

        filler = 0
        while relax and _rva_load(ld) is None and filler < 3:
            j = i - 3 - filler
            if j < 0:
                break
            mid = fn.instructions[pcs[j + 1]]
            def _alias(n):  # 64-bit GPR name -> its 32-bit alias
                return n + 'd' if n[1:2].isdigit() else 'e' + n[1:]
            forbid = {ins.reg_name(rr), _alias(ins.reg_name(rr)),
                      ins.reg_name(rb), _alias(ins.reg_name(rb))}
            clobber = False
            for op in mid.operands:
                # capstone CS_AC_WRITE == 2 (getattr guard: older detail-less decodes)
                if op.type == x86.X86_OP_REG and (getattr(op, 'access', 0) & 2):
                    if mid.reg_name(op.reg) in forbid:
                        clobber = True
                        break
            if clobber:
                break
            filler += 1
            ld = fn.instructions[pcs[i - 2 - filler]]
        m = _rva_load(ld)
        li = i - 2 - filler          # index of the found load (the count scan's upper bound)
        lea_targets = None           # --switch-lea-base: precomputed target set (two-level)
        lea_gap = 0
        if m is None and lea_base:
            # --switch-lea-base: the add's base register is re-derived by a rip-relative
            # LEA of the image base (the RVA load clobbered its own base - its 32-bit
            # destination is the base the address used). The LEA is at most two
            # non-clobbering instructions before the add; the load at most two
            # non-clobbering instructions before the LEA.
            def _writes(cand, names):
                for op in cand.operands:
                    if op.type == x86.X86_OP_REG and (getattr(op, 'access', 0) & 2) \
                            and cand.reg_name(op.reg) in names:
                        return True
                return False

            def _alias2(n):
                return n + 'd' if n[1:2].isdigit() else 'e' + n[1:]

            soft = {ins.reg_name(rr), _alias2(ins.reg_name(rr)),
                    ins.reg_name(rb), _alias2(ins.reg_name(rb))}
            soft_rr = {ins.reg_name(rr), _alias2(ins.reg_name(rr))}   # the load destination:
            # the 32-bit form (zero-extended into rr) is the very reason the base lea exists
            j = i - 2
            gap2 = 0
            while j >= 0 and gap2 <= 2:
                cand = fn.instructions[pcs[j]]
                if cand.mnemonic == 'lea' and len(cand.operands) == 2 \
                        and cand.operands[0].type == x86.X86_OP_REG and cand.operands[0].reg == rb \
                        and cand.operands[1].type == x86.X86_OP_MEM:
                    mm = cand.operands[1].mem
                    if mm.base and ins.reg_name(mm.base) == 'rip' and not mm.index \
                            and cand.address + cand.size + mm.disp == image.base:
                        k2 = j - 1
                        gap1 = 0
                        while k2 >= 0 and gap1 <= 2:
                            c2 = fn.instructions[pcs[k2]]
                            if c2.mnemonic in ('mov', 'movsxd') and len(c2.operands) == 2 \
                                    and c2.operands[0].type == x86.X86_OP_REG \
                                    and c2.reg_name(c2.operands[0].reg) in soft_rr \
                                    and c2.operands[1].type == x86.X86_OP_MEM:
                                m2 = c2.operands[1].mem
                                if m2.index and m2.scale == 4 and c2.operands[1].size == 4:
                                    ld, m, li = c2, m2, k2
                                    lea_gap = gap1 + gap2
                                    break
                            if _writes(c2, soft):
                                break
                            gap1 += 1
                            k2 -= 1
                    break
                if _writes(cand, soft):
                    break
                gap2 += 1
                j -= 1
            if m is not None:
                # TWO-LEVEL shape: the RVA table is indexed by a BYTE loaded from an index
                # table keyed by the value the `cmp` bounds (movzx idx,[b+v+d1]; the RVA
                # table then has only max(index)+1 entries, NOT cmp_count). Reading it
                # linearly would run off the table into code - the reachable set is
                # { rva_table[index_table[v]] : v < count }, the exact runtime semantics.
                vreg, cnt = None, None
                for j in range(max(0, i - 12), li):
                    c = fn.instructions[pcs[j]]
                    if c.mnemonic == 'cmp' and len(c.operands) == 2 and c.operands[1].type == x86.X86_OP_IMM \
                            and c.operands[0].type == x86.X86_OP_REG and 0 <= c.operands[1].imm < 4096:
                        cnt = c.operands[1].imm + 1
                        vreg = c.reg_name(c.operands[0].reg)
                idx_mm = None
                if vreg is not None:
                    for k3 in range(li - 1, max(0, li - 4), -1):
                        c3 = fn.instructions[pcs[k3]]
                        if c3.mnemonic == 'movzx' and len(c3.operands) == 2 \
                                and c3.operands[1].type == x86.X86_OP_MEM and c3.operands[1].size == 1:
                            mm3 = c3.operands[1].mem
                            # the cmp's operand is usually the 32-bit alias of the index
                            # register the movzx uses (edx vs rdx): compare register families
                            if mm3.index and _to64(c3.reg_name(mm3.index)) == _to64(vreg) and mm3.scale == 1:
                                idx_mm = mm3
                                break
                        if _writes(c3, soft):
                            break
                if idx_mm is not None and cnt is not None:
                    itable = image.base + idx_mm.disp
                    js, ok = [], True
                    for v in range(cnt):
                        try:
                            b1 = image.read(itable + v, 1)
                        except Exception:
                            ok = False
                            break
                        if not b1 or len(b1) < 1:
                            ok = False
                            break
                        js.append(b1[0])
                    tg = []
                    if ok:
                        for jj in sorted(set(js)):
                            try:
                                raw = image.read(image.base + m.disp + 4 * jj, 4)
                            except Exception:
                                ok = False
                                break
                            if not raw or len(raw) < 4:
                                ok = False
                                break
                            t = image.base + int.from_bytes(raw, 'little')
                            if not image.executable(t):
                                ok = False
                                break
                            tg.append(t)
                    lea_targets = tg if ok and tg else None
                    if lea_targets is None:
                        m = None          # the mapped read failed: drop the site entirely
        if m is not None and lea_targets is None and G.get('switch_two_level') \
                and G.get('two_level_cur') not in G.get('two_level_exclude', ()):
            # --switch-two-level (Odin 3 ntdiag census 2026-11-24, LEA-seeded lib: the top remaining
            # JobThread burst-fix keys are cases of this shape): the TWO-LEVEL MSVC table whose RVA
            # load keeps its base register (so the strict/relaxed rule above matches it), e.g.
            #     cmp eax, 0x5a ; ja default            (bounds the switch value v)
            #     movzx eax, byte ptr [r8+rax+IDX]      (index table, same base r8)
            #     mov ecx, dword ptr [r8+rax*4+TBL]     (RVA table indexed by the byte)
            #     add rcx, r8 ; jmp rcx
            # The strict path reads cmp_count RVAs linearly - past the short RVA table into the
            # byte table and code - and drops the site, so every case left NT. Here the reachable
            # set is the exact runtime semantics { TBL[IDX[v]] : v <= imm }, validated like the
            # --switch-lea-base two-level branch (every target executable, else the site keeps the
            # unchanged strict handling). Published as a SOFT site (the build ladder may drop it).
            iname = _to64(ld.reg_name(m.index)) if m.index else None
            mz = None
            k3 = li - 1
            while iname and k3 >= max(0, li - 4):
                c3 = fn.instructions[pcs[k3]]
                if c3.mnemonic == 'movzx' and len(c3.operands) == 2 and c3.operands[0].type == x86.X86_OP_REG \
                        and _to64(c3.reg_name(c3.operands[0].reg)) == iname \
                        and c3.operands[1].type == x86.X86_OP_MEM and c3.operands[1].size == 1:
                    mm3 = c3.operands[1].mem
                    if mm3.index and mm3.scale == 1 and mm3.base == m.base:
                        mz = (k3, mm3)
                    break
                if any(op.type == x86.X86_OP_REG and (getattr(op, 'access', 0) & 2)
                       and _to64(c3.reg_name(op.reg)) in (iname, _to64(ld.reg_name(m.base)))
                       for op in c3.operands):
                    break
                k3 -= 1
            if mz is not None:
                vfam = _to64(fn.instructions[pcs[mz[0]]].reg_name(mz[1].index))
                cnt2 = None
                for j in range(max(0, i - 16), mz[0]):
                    c = fn.instructions[pcs[j]]
                    if c.mnemonic == 'cmp' and len(c.operands) == 2 and c.operands[1].type == x86.X86_OP_IMM \
                            and c.operands[0].type == x86.X86_OP_REG and 0 <= c.operands[1].imm < 4096 \
                            and _to64(c.reg_name(c.operands[0].reg)) == vfam:
                        cnt2 = c.operands[1].imm + 1
                if cnt2 is not None:
                    tg, ok = [], True
                    try:
                        js = image.read(image.base + mz[1].disp, cnt2)
                    except Exception:
                        js, ok = b'', False
                    if not js or len(js) < cnt2:
                        ok = False
                    if ok:
                        for jj in sorted(set(js)):
                            try:
                                raw = image.read(image.base + m.disp + 4 * jj, 4)
                            except Exception:
                                ok = False
                                break
                            if not raw or len(raw) < 4:
                                ok = False
                                break
                            t = image.base + int.from_bytes(raw, 'little')
                            if not image.executable(t):
                                ok = False
                                break
                            tg.append(t)
                    if ok and tg:
                        lea_targets = tg
                        lea_gap = 0
                        st2 = G.setdefault('switch_two_level_stats', {'sites': 0, 'targets': 0})
                        st2['sites'] += 1
                        st2['targets'] += len(set(tg))
        if m is None:
            continue
        table = image.base + m.disp
        count = None
        for j in range(max(0, i - 12), li):
            c = fn.instructions[pcs[j]]
            if c.mnemonic == 'cmp' and len(c.operands) == 2 and c.operands[1].type == x86.X86_OP_IMM \
                    and c.operands[0].type == x86.X86_OP_REG and 0 <= c.operands[1].imm < 4096:
                count = c.operands[1].imm + 1
        if lea_targets is not None:
            targets = lea_targets           # the two-level mapped set (already validated)
        else:
            targets = []
            for k in range(count if count else 256):
                try:
                    raw = image.read(table + 4 * k, 4)
                except Exception:
                    break
                if not raw or len(raw) < 4:
                    break
                t = image.base + int.from_bytes(raw, 'little')
                if not image.executable(t):
                    if count:
                        targets = []
                    break
                targets.append(t)
        if targets:
            out[pc] = sorted(set(targets))
            if relax and filler:
                relax_found[pc] = filler
            if lea_targets is not None:
                lea_found[pc] = lea_gap      # soft site: the ladder may drop it
    if relax:
        G['switch_relax_last'] = dict(relax_found)
        if relax_found:
            stats = G.setdefault('switch_relax_stats', {'sites': 0, 'targets': 0, 'functions': 0})
            stats['sites'] += len(relax_found)
            stats['targets'] += sum(len(out[s]) for s in relax_found)
            stats['functions'] += 1
    if relax or lea_base:
        soft = dict(relax_found)
        for k2, v in lea_found.items():
            soft.setdefault(k2, v)
        G['switch_soft_last'] = soft
        if lea_found:
            stats = G.setdefault('switch_lea_base_stats', {'sites': 0, 'targets': 0, 'functions': 0})
            stats['sites'] += len(lea_found)
            stats['targets'] += sum(len(out[s2]) for s2 in lea_found if s2 in out)
            stats['functions'] += 1
    return out

def build_function(image, target, ends, starts, jumps, merge=None):
    """Lift one NT function.  merge: {root: [(lo,hi)]} of chained unwind fragments
    (--merge-fragments): the function is built from its parent range PLUS all its chained
    fragment ranges (followed to the chain root), bounded by .pdata on every range - no
    accidental 16 KiB window, no bleed into neighbour functions.  The budget/limit scale
    with the union span (chain_bounded); fragments never become entries.  Composes with the
    switch paths: the heuristic scan runs over the merged decode (its tables may live in
    fragment code) and proven/jumps-file cases may point into the fragments; extra_ranges
    makes those addresses local instead of rejecting them."""
    from lift import Function, Unsupported, body_limits_for_span
    extra = merge.get(target) if merge else None
    span = max(0, ends.get(target, target) - target)
    if extra:
        span = max(span, max(hi for _lo, hi in extra) - target)
        budget, limit = body_limits_for_span(span, chain_bounded=True)
    else:
        budget, limit = body_limits_for_span(span)
    local = jumps.get(target) if jumps else None
    sr = G.get('switch_root', {}).get(target) if not local else None
    if G.get('switch_heuristic'):
        # decode like the normal path (bound None for .pdata functions incl. ones with jumps-file entries - the old
        # bound=pdata-end path raised Unsupported whenever a real case lay beyond it and then dropped ALL cases;
        # next unwind start for leaves), union per site: heuristic tables of that decode + proven (sr) + jumps file
        # (local); decode again; fall back to the normal path on any failure.
        hb = None
        if target not in ends:
            k = bisect.bisect_right(starts, target)
            inside = k > 0 and ends[starts[k - 1]] > target
            if not inside and k < len(starts):
                hb = starts[k]
        # merged roots decode their exact parent extent (+ the fragment windows), not the
        # unbounded window: the heuristic scan then also sees the fragment dispatchers.
        hb = ends.get(target) if extra else hb
        known = {}
        for src in (local, sr):
            for site, ts in (src or {}).items():
                known.setdefault(site, set()).update(ts)
        G['two_level_cur'] = target   # --switch-two-level-exclude is keyed by the NT target being built
        try:
            base_fn = Function(image, target, hb, max_instructions=budget, max_span=limit, allow_calls=True,
                               allow_tail=True, allow_indirect_calls=True, allow_untranslated=True,
                               local_indirect_targets={k2: sorted(v) for k2, v in known.items()} or None,
                               extra_ranges=extra)
            heur = _heuristic_switch_targets(image, base_fn)
            if heur or known:
                merged = {k2: set(v) for k2, v in known.items()}
                for site, ts in heur.items():
                    merged.setdefault(site, set()).update(ts)
                # --switch-relax fixpoint: a relaxed site's cases pull NEW code into the
                # decode whose own PIC switches were invisible to the first scan (e.g. site
                # 0x140fe1ca1 hides behind site 0x140fdfdc0's cases). Re-scan the widened
                # decode and re-decode until no target set grows (<= 4 rounds). OFF keeps
                # the single-shot shape (rounds=1): byte-identical.
                rounds = 4 if (G.get('switch_relax') or G.get('switch_lea_base')) else 1
                fn_best = None
                for _ in range(rounds):
                    # A WIDER rebuild can fail lifting (a relaxed table pointed outside
                    # the extent / at undecodable bytes). That only proves THIS round's
                    # target set wrong: keep the last fully-proven shape (fn_best) and
                    # stop - never let the failure escape to the outer except, which
                    # would also discard the proven strict sites of this same function.
                    # Round 1 failing (fn_best None) drops to the strict retry ladder.
                    try:
                        fn2 = Function(image, target, hb, max_instructions=budget, max_span=limit, allow_calls=True,
                                       allow_tail=True, allow_indirect_calls=True, allow_untranslated=True,
                                       local_indirect_targets={k2: sorted(v) for k2, v in merged.items()},
                                       extra_ranges=extra)
                    except Exception:
                        break
                    if fn2.untranslated or fn2.prefix_stops:
                        break
                    fn_best = fn2
                    if rounds == 1:
                        break
                    heur2 = _heuristic_switch_targets(image, fn_best)
                    grew = False
                    for site, ts in heur2.items():
                        cur = merged.setdefault(site, set())
                        n0 = len(cur)
                        cur.update(ts)
                        if len(cur) > n0:
                            grew = True
                    if not grew:
                        break
                if fn_best is not None:
                    return fn_best
                # --switch-relax retry ladder: a relaxed site with a wrong table guess can
                # fail fn2 (or leave untranslated code); retry WITHOUT the relaxed sites
                # (the exact OFF shape) before falling through. OFF: no relaxed sites exist,
                # so this branch is unreachable and every output byte is unchanged.
                relaxed_now = G.get('switch_soft_last') \
                    if (G.get('switch_relax') or G.get('switch_lea_base')) else None
                if relaxed_now:
                    strict = {k2: sorted(v) for k2, v in merged.items() if k2 not in relaxed_now}
                    if len(strict) < len(merged):
                        try:
                            fn3 = Function(image, target, hb, max_instructions=budget, max_span=limit,
                                           allow_calls=True, allow_tail=True, allow_indirect_calls=True,
                                           allow_untranslated=True,
                                           local_indirect_targets=strict or None, extra_ranges=extra)
                            if not fn3.untranslated and not fn3.prefix_stops:
                                return fn3
                        except Exception:
                            pass
        except Exception:
            pass
    if sr:
        # --switch-proofs (arm N3x nttarget census): proven switch tables keyed by their CHAIN ROOT. The NT
        # function of the root already follows its chained fragments by CFG (no bound); the Tier-0 jumps file
        # keys these switches by the fragment, so NT emitted `switch(t){default:}` and every case left NT through
        # the dispatcher. Same CFG (bound None) + the case targets; any lift failure keeps the old shape.
        # Merged: the exact parent extent + fragment windows (the cases may live in fragments).
        try:
            return Function(image, target, ends.get(target) if extra else None, max_instructions=budget,
                            max_span=limit, allow_calls=True, allow_tail=True, allow_indirect_calls=True,
                            allow_untranslated=True, local_indirect_targets=sr, extra_ranges=extra)
        except Exception:
            pass
    bound = ends.get(target) if (local or extra) else None
    if target not in ends and not local:
        k = bisect.bisect_right(starts, target)
        inside = k > 0 and ends[starts[k - 1]] > target
        if not inside and k < len(starts):
            bound = starts[k]
    try:
        return Function(image, target, bound, max_instructions=budget, max_span=limit, allow_calls=True,
                        allow_tail=True, allow_indirect_calls=True, allow_untranslated=True,
                        local_indirect_targets=local, extra_ranges=extra)
    except Unsupported:
        if not local:
            raise
        return Function(image, target, None, max_instructions=budget, max_span=limit, allow_calls=True,
                        allow_tail=True, allow_indirect_calls=True, allow_untranslated=True,
                        extra_ranges=extra)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--write-header', action='store_true')
    ap.add_argument('--check-header', action='store_true')
    ap.add_argument('--image')
    ap.add_argument('--out')
    ap.add_argument('--targets', default='all')
    ap.add_argument('--jumps')
    ap.add_argument('--direct-imports', action='store_true',
                    help='opt-in: `call [rip+IAT]` whose loader-filled value is a known import thunk calls '
                         'the driver se_imp_<thunk> function directly (se64_nt_import64); NULL keeps se_call')
    ap.add_argument('--tso', choices=TSO_MODES, default='off',
                    help='x86-TSO mapping for plain guest accesses in the PARALLEL profile (plan 4.9): '
                         'off = today byte-identical plain/relaxed output (serial profile, correct under the '
                         'turn); ldar-stlr/ldapr-stlr/dmb = every access ordered (see tools/se64/tso/OPTIONS.md); '
                         'atomic-acqrel = ldapr-stlr as C11 acquire/release atomics instead of volatile asm '
                         '(LDAPUR/STLUR offsets with -march=armv8.4-a; tools/se64/tso/ATOMIC-ACQREL.md); '
                         '*-class / *-class-ro add per-access-class privatization (stack-private / +read-only '
                         'image loads stay plain). Writes a variant native_tier64.h into OUT/src which shadows '
                         'the repo header for the generated units; the repo header is never modified.')
    ap.add_argument('--tso-unaligned', choices=('branch', 'lse2'), default='branch',
                    help='unaligned strategy for the ordered mappings: branch = alignment test + cold '
                         'barriered fallback (sound everywhere); lse2 = no test, ordered accesses are '
                         'single-copy atomic unaligned-within-16B on FEAT_LSE2 cores (16B-crossing faults '
                         '-> MMU stop). Choose lse2 only after tools/se64/tso/tso_feat64 verified the SoC.')
    ap.add_argument('--vector-fp', action='store_true',
                    help='opt-in: emit a NEON/SSE vector fast path for the packed SSE/SSE2 float ops (addps/subps/mulps/divps/sqrtps/addpd/subpd/mulpd, cvtdq2ps/cvtps2dq/cvttps2dq/cvtpd2ps/cvtps2pd): ONE vector operation commits the result iff no pending error + default MXCSR mode + the op-dependent NaN/range condition holds for ALL lanes; otherwise the per-lane sn_fp_scalar code runs unchanged as the fallback. Default OFF = byte-identical unit output. Writes a variant native_tier64.h into OUT/src (like --tso); the repo header is never modified.')
    ap.add_argument('--vector-int', action='store_true',
                    help='opt-in: exact vector fast paths for the packed SSE integer/permute ops that are still emitted per-lane or as memcpy runs (shufps/pshufd/unpck*/movlhps/movhlps/psrldq/pshuflw/pshufhw byte permutes; padd*/psub*/pmulld/pcmpeq*/pcmpgt*/psll*/psrl*/psra* lane loops; movmskps) plus a guarded fast path for the MINPS/MAXPS/CMPPS/CMPSS slow statements (commits only in the default MXCSR mode with NaN-free zero-or-normal inputs, exactly like --vector-fp: NaN/denormal lanes take the exact SDM helper). Integer helpers are unconditional and bit-exact. Default OFF = byte-identical unit output. Writes a variant native_tier64.h into OUT/src (like --tso).')
    ap.add_argument('--leaf-targets', action='store_true',
                    help='opt-in (arm N3s census): also emit LEAF functions (no .pdata entry) reached by direct call/tail from NT code, to a fixpoint; bounded at the next unwind start like the Tier-0 body rule. Default OFF = byte-identical output.')
    ap.add_argument('--data-code-pointers', action='store_true',
                    help='opt-in, needs --leaf-targets: code pointers in .rdata/.data that point into .text outside every .pdata range at a plausible function start (16-byte aligned, or preceded by int3/ret padding) seed the leaf fixpoint (vtable leaf functions). Default OFF = byte-identical.')
    ap.add_argument('--switch-two-level', action='store_true',
                    help='opt-in, needs --switch-heuristic: exact case sets for TWO-LEVEL MSVC jump tables whose RVA load keeps its base register (movzx idx,byte[rB+rV+IDX]; mov r32,[rB+idx*4+TBL]; add; jmp) = { TBL[IDX[v]] : v <= cmp imm }, published as soft sites. Default OFF = byte-identical.')
    ap.add_argument('--switch-two-level-exclude', default=None, metavar='FILE',
                    help='hex NT targets that keep the strict switch handling (functions a --switch-two-level run made ineligible: the two-pass no-regression rule).')
    ap.add_argument('--lea-code-pointers', action='store_true',
                    help='opt-in, needs --leaf-targets: RIP-relative LEA targets in .text that pass the --data-code-pointers plausibility filter (outside .pdata, not chained, 16-byte aligned or after int3/ret padding) seed the leaf fixpoint (job/callback leaf functions whose address is only formed in code). Default OFF = byte-identical.')
    ap.add_argument('--extra-seeds', default=None, metavar='FILE',
                    help='opt-in, needs --leaf-targets: whitespace-separated hex VAs observed on device as NT-leaving dispatcher targets (se64.ntdiag ntdtf census) seed the leaf fixpoint; structural rules only (in .text, outside .pdata, not chained). Default OFF = byte-identical.')
    ap.add_argument('--switch-proofs', default=None,
                    help='opt-in (arm N3x census): whole_image_switches64.py proofs JSON; proven switch tables are attached to their chain-root NT function (cases become local gotos instead of dispatcher tails). Default unset = byte-identical.')
    ap.add_argument('--switch-heuristic', action='store_true',
                    help='opt-in (arm N3y census): MSVC RVA jump tables not admitted by the strict proof become local cases (exactness independent of the table: listed targets are what the jmp does; missing ones take the default path). Default OFF = byte-identical.')
    ap.add_argument('--switch-relax', action='store_true',
                    help='opt-in (arm O1 census, se64-glm-ntresid1): the PIC switch heuristic ALSO admits a '
                         'bounded run (<=3) of non-clobbering filler instructions between the RVA table load '
                         'and the base add (`mov r32,[rB+rI*4+disp]` ... filler ... `add rR,rB` ... `jmp rR` - '
                         'e.g. the default-path index copy `mov eax,r8d` of the record dispatcher at '
                         '0x140fdfdb2). Without it the whole computed-dispatch hot body of a merged chained '
                         'fragment stays undecoded and every record jump tail-dispatches into Tier-0 '
                         '(O1: ~7.8M/min NT-via-dispatch from one fragment). A relaxed site that fails the '
                         'decode falls back to the strict-only sites (the exact OFF shape). Requires '
                         '--switch-heuristic; default OFF = byte-identical.')
    ap.add_argument('--flags-passthrough', action='store_true',
                    help='opt-in (arm O1 census, se64-glm-ntresid1): variable-count shifts '
                         '(shl/shr/sar/sal/rol/ror/rcl/rcr with a register count) are modelled as '
                         'conditional overwrites for flag liveness (live_in = live_out: a preserved bit '
                         'only matters when a downstream reader exists) instead of unconditionally '
                         'reading their whole kill set. The old model flags every '
                         '`call; mov ecx,eax; shr r,cl` count-scaling idiom as "flags live after call" '
                         'with a live-out no instruction produces - which is what keeps the widened '
                         'fragment hot body (and 152 whole functions in full23n) out of NT. Real reader '
                         'chains still raise at the call. Default OFF = byte-identical.')
    ap.add_argument('--test-mem-flags', action='store_true',
                    help='opt-in (arm O1 census, se64-glm-ntresid2): capstone 5.0.7 reports '
                         'eflags == 0 for TEST whose first operand is MEMORY (test [mem],reg / '
                         'test [mem],imm), unlike every other flag-writing ALU form. The flag '
                         'liveness then believes the TEST preserves the flags, a downstream '
                         'conditional pulls them across the preceding call and the function raises '
                         'Ineligible("flags live after call") - the guard that keeps the merged '
                         '0x140fd8190 record-loop family (retsite 0x140fd865f) and 33 more '
                         'families out of NT on full24 (34 of the 36). With the flag the analyser '
                         'uses capstone\'s own `test reg,reg` kill mask (SF/ZF/PF set, CF/OF '
                         'cleared, AF undefined = destroy all six, read none) for those sites; '
                         'the emitted code is unchanged for every already-eligible function '
                         '(liveness is eligibility-only), so the only output change is the newly '
                         'emitted units. Default OFF = byte-identical.')
    ap.add_argument('--rep-string-flags', action='store_true',
                    help='opt-in (arm full25 residual census, se64-glm-ntresid3): the REP byte '
                         'string statements (`rep movsb`/`rep stosb`, lifted by lift_ext_simdint '
                         'as a step-counted loop) read ONLY the direction flag - their text checks '
                         'c->flags&0x400 and stops SE_TRAP on DF=1, and SDM MOVS/STOS leave every '
                         'arithmetic flag untouched. The generic slow-statement rule "text mentions '
                         'c->flags -> reads ALLFLAGS" therefore over-reads them, and a '
                         '`call; ...; rep movsb` chain with no flag producer between raises '
                         'Ineligible("flags live after call") - the exact shape of the last two '
                         'flag-reader families of the full25 recipe (0x141236610, 0x1412f9e00; '
                         '3677 bytes / 804 decoded instructions running as Tier-0, the heaviest '
                         'remaining ineligible class by static size and instruction count). With '
                         'the flag those statements model no flag read, matching the existing '
                         'se_rep_stos* precedent (HELPER_REGS models the DF-reading stos helpers '
                         'without flag reads); a REAL reader chain still raises. Liveness is '
                         'eligibility-only: the emitted code is unchanged for every '
                         'already-eligible function. Default OFF = byte-identical output.')
    ap.add_argument('--switch-lea-base', action='store_true',
                    help='opt-in (arm O1 census, se64-glm-ntresid2): the PIC switch heuristic ALSO admits '
                         'the TWO-LEVEL MSVC dispatcher whose RVA table load clobbers its own base register '
                         '(the 32-bit destination IS the base), so the image base is re-derived by a '
                         'rip-relative LEA between the load and the add: `movzx idx,[b+v+d1]; '
                         'mov r32,[b+idx*4+d2]; lea rB,[rip+K] (K anchors the image base); add rR,rB; '
                         'jmp rR` - the shape of 0x140b7643b..0x140b76454, the only weighted '
                         'default-only switch residual of full24 (85.5k dispatches/min on the O1 census; '
                         'its case bodies run as the Tier-0 interpreter). The LEA proves rB at the add; '
                         'the load base stays an assumption exactly like the strict rule\'s "rB holds the '
                         'image base" and is validated the same way (every table entry must land in '
                         'executable code or the site is dropped). Soft sites: a failed widened decode '
                         'drops them through the same ladder as --switch-relax. Requires --switch-heuristic; '
                         'default OFF = byte-identical.')
    ap.add_argument('--itail-fast', action='store_true',
                    help='opt-in (arm N3s census): indirect tail jumps (jmp reg / jmp [mem]) whose runtime target is an NT entry enter it directly (nt_lookup_fast64 + musttail, the static-tail protocol) instead of nt_tail_dispatch64 under the turn. Default OFF = byte-identical.')
    ap.add_argument('--call-check-split', action='store_true',
                    help='opt-in (ntcall1): NT->NT call return check `rc|(C->rip!=ret)` split into two unlikely '
                         'branches (same predicate, same nt_bubble64 target): -1 ARM instruction per NT call '
                         'site return. Default OFF = byte-identical.')
    ap.add_argument('--inline-leaves', type=int, default=0, metavar='BUDGET',
                    help='opt-in (ntinline1): an NT->NT direct `call rel32` to a proven NT LEAF of at most '
                         'BUDGET guest instructions (only fast statements, local jcc/jmp, ret, trap: no call, '
                         'import, tail, indirect transfer or slow statement) is emitted INSIDE the caller on the '
                         'caller\'s locals: the guest return-address push stays (exact guest stack), every ret '
                         'pops the slot and compares it with the pushed resume address (mismatch = publish the '
                         'exact call state + the nt_bubble64 route), no publish/reload/bl/prologue. The '
                         'out-of-line NT function and the entry table are unchanged. 0 (default) = '
                         'byte-identical.')
    ap.add_argument('--abi-v2-pub', action='store_true',
                    help='opt-in (ntcall1): the safe subset of --abi-v2 (implies the same PRE proofs): '
                         'skip the after-call reload of a callee-saved unit at an NT->NT direct call ONLY '
                         'when the unit is PUBLISHED at that call (C->r[u]=L.r[u] just executed) and the '
                         'callee provably preserves it - the reload is then a pure dead move. NO liveness '
                         're-run, so no reload moves to other sync points (the -25 %% mechanism of '
                         '--abi-v2, abiv2why1). Default OFF = byte-identical.')
    ap.add_argument('--abi-v2', action='store_true',
                    help='opt-in (plan 4.4 v2): keep the Win64 callee-saved units (RBX,RBP,RDI,SI,'
                         'R12-R15,XMM6-15) in the caller\'s locals across an NT->NT direct call when '
                         'the callee provably preserves them (own spill/restore discipline O1-O3, '
                         'propagated interprocedurally over the NT call graph; works without unwind '
                         'info, so --leaf-targets / --data-code-pointers callees are proven too): '
                         'the after-call reload L.r[u]=C->r[u] is a dead move and is skipped. The '
                         'publish before the call and the cold bubble path stay exactly v1: a '
                         'Tier-0/deopt/exception observation point inside the callee subtree '
                         '(error/poll/rip-escape return cascading into nt_bubble64, slow-op body, '
                         'import/dispatch) executes with the full C, so the publish must happen in '
                         'the caller frame that owns the value (replay-proven: publish-skipping '
                         'diverged 3 capsule entries). Every other site keeps the v1 protocol; '
                         'extra-image (--extra-image) bodies always keep v1. Default OFF = '
                         'byte-identical unit output.')
    ap.add_argument('--bridge-direct', action='store_true',
                    help='opt-in (arm N3x nttarget census: ~4.8 M/min of main dispatcher targets are D3D11/DXGI bridge '
                         'thunks, all turn-bound through the generic chain): an icall/itail whose runtime target lies in '
                         'a bridge thunk bank (se64_nt_bridge_range64) asks ONE driver entry '
                         '(se64_nt_bridge_try64, inlined at the site, -> the driver se64_nt_bridge_entry64, installed at '
                         'arming like the import table) to run the call with the dispatcher\'s bridge route semantics '
                         '(the d3dtf \'2b\' gate+route verbatim, the exact nt_se_call64/nt_tail_dispatch64 call-out '
                         'bracket and stack/prediction protocol), skipping the generic dispatch chain. Not served = '
                         'the unchanged se_call chain, byte-identical. Default OFF = byte-identical.')
    ap.add_argument('--merge-fragments', action='store_true',
                    help='opt-in (arm N2d/N4d2 ntretsite census: the hot NT-via-dispatch callers sit in ONE 18 KB '
                         'chained unwind fragment): build each NT function from its parent range PLUS all its chained '
                         'fragment ranges (UNW_FLAG_CHAININFO, followed to the chain root): jumps between them become '
                         'local gotos and fragment instructions get labels inside the parent function, so control never '
                         'leaves NT through nt_tail_dispatch64 for its own fragments. Composes with every other flag: '
                         'proven/heuristic switch cases are scanned inside the merged union, leaf discovery runs over '
                         'the merged body, the abi-v2 summary covers the merged function as ONE callee, itail/imports '
                         'unchanged. Fragments never become NT entries (9098f19d kept); a root that would lose '
                         'eligibility falls back to the unmerged shape. Default OFF = byte-identical output. Implies '
                         'the fragment-range table (nt_frag.c, SE64_NT_FRAGCOUNT diagnostics).')
    ap.add_argument('--frag-table', action='store_true',
                    help='opt-in: emit ONLY the chained-fragment range table (nt_frag.c) without merging '
                         '(A/B measurement of fragment-target tail dispatches; no generated code change)')
    ap.add_argument('--max-instructions', type=int, default=6000)
    ap.add_argument('--unit-instructions', type=int, default=60000, help='instructions per generated unit')
    ap.add_argument('--extra-image', action='append', metavar='TAG:PATH[:BASE]',
                    help='opt-in multi-image mode: also generate NT units + a per-image table for a pinned '
                         'redistributable image (tools/se64/redist64.py pin, matched by sha256). TAG is a C '
                         'identifier fragment for the per-image symbols; BASE (optional) must equal the pinned '
                         'guest load address. The image view is the EXACT guest-visible memory child_redist_jump '
                         'maps (redist64.mapped_image: loader-bound IAT slots), so `--direct-imports` marks the '
                         'redist IAT calls that are bound to a main-image import thunk; slots bound to an explicit '
                         'stop address keep the se_call route. Targets = .pdata function starts (chained fragments '
                         'excluded, same rule as the main image) plus the pinned import-thunk implementation '
                         'entries (dispatch entry points of child_redist_jump; several are leaf routines without '
                         'unwind info). Emits nt_unit_<tag>_*.c + nt_table_<tag>.c + nt_images.c (descriptor '
                         'se_nt_extra_images64 for the driver, nt_driver64.h se64_nt_load_extra64). Without this '
                         'option every output byte is unchanged. Requires --image (merged single-library build).')
    ap.add_argument('--redist-nt', action='store_true',
                    help='opt-in turn policy (R21 step 2): import calls to redist thunks whose pinned '
                         'implementation is PROVEN pure by redist_purity64.py from the IAT-bound guest bytes '
                         '(leaf: no calls, no writable image data / IAT / TLS, memory only via caller '
                         'registers or read-only image constants) become NT->NT calls with NO turn, in front '
                         'of the driver import table. impure entries (any call, e.g. X3DAudioCalculate) keep '
                         'the turn-bound dispatch route. pure_const rows (read-only image constants, e.g. '
                         'D3DXVec3Normalize) additionally require the redist image mapped: the resolver '
                         'declines until a cached region scan proves it (the dispatch route maps it on first '
                         'use). Emits nt_redist64.h (inline thunk -> impl resolver used by the units) and the '
                         'mapping helper in nt_images.c. Requires --extra-image; without this option every '
                         'output byte is unchanged.')
    ap.add_argument('--redist-guard', action='store_true',
                    help='opt-in (R21 ntcode1): with --redist-nt, nt_redist64.h gets an inline unsigned range '
                         'test over the rows\' thunk window in front of the (now noinline) resolver switch: a '
                         'thunk outside the window returns 0 exactly like the switch default, without the '
                         'out-of-line call clang emitted at every icall/import site that misses the NT lookup '
                         '(bridge virtuals, Tier-0 targets). Only nt_redist64.h changes; units are unchanged. '
                         'Default OFF = byte-identical output.')
    ap.add_argument('--redist-subset', action='store_true',
                    help='opt-in device fit (R21 ntredist2): with --redist-nt, each extra image emits ONLY '
                         'the units holding the pure import targets and their NT callees (transitive closure '
                         'over direct NT calls, walked from the pure impl roots; the roots are proven leaves, '
                         'so the keep set is small). The per-image table lists only those entries - every '
                         'other redist function keeps the unchanged dispatch route (Tier-0 under the turn) - '
                         'and the merged single library stays at main-image size plus a few small redist '
                         'units instead of the whole lifted redist image (887 MB of generated C for the two '
                         'pinned DLLs). An image with no pure row is skipped entirely. Default OFF = '
                         'byte-identical output.')
    ap.add_argument('--engfixes', action='store_true',
                    help='opt-in (se64-opus-engfixes / engfixes2 / engfixes3): wrap 15 pinned GOG 1.6.1179.0 hot functions '
                         '(0x140cfaea0 JobQueue::FindBestJob, 0x1402ff1a0 NiTransform::Multiply, '
                         '0x1401dffd0 TESForm::LookupByID, 0x140e2ac80 BSCullingProcess::TestBaseVisibility3, '
                         '0x1414abfb0 NiTransform->ShaderMat4, 0x140e0b530 BSMultiBoundAABB::Func41, '
                         '0x140bc4aa0 hkaPose->NiTransform bone sync, 0x140d39ef0 NiBound::Update, '
                         '0x140d41930 NiCullingProcess::Process, 0x140bd67d0 hkaSkeletonUtils::transformLocalPoseToModelPose, '
                         '0x14147c1b0 BSFadeNode::UpdateFadeDist, 0x140d3bc70 NiBound::Merge, '
                         '0x14147cb10 BSRenderPass list splice, 0x140a99d10 hkCrcStreamWriter::vfunc_4, '
                         '0x140c3ab20 hkaSplineCompressedAnimation 40-bit quat unpack) '
                         'with fail-closed SHA-256-verified native C kernels from nt_engfixes64.h gated at '
                         'runtime by SE64_ENGFIXES=1 (default OFF). Every wrapped target keeps its verbatim '
                         'lifted nt_<addr>_orig fallback and is excluded from --inline-leaves. Fails closed '
                         'if any pinned SHA-256 mismatches. Default OFF = byte-identical output.')
    ap.add_argument('--ctdfixes', action='store_true',
                    help='opt-in fail-closed stability & gameplay-bug fixes (se64_ctdfixes64.h, runtime-gated '
                         'by SE64_CTDFIXES; default OFF = byte-identical output). Verifies 16 pinned GOG '
                         '1.6.1179.0 SHA-256 byte ranges before wrapping/patching the 6 confirmed unfixed '
                         'sites (SaveGameMaxSize write cap, DoublePerkApply, CellInit, '
                         'AnimationLoadSignedCrash, VerticalLookSensitivity, WaterflowAnimation). Zero '
                         'private PE bytes in git.')
    ap.add_argument('--mnfixes', action='store_true',
                    help='opt-in (strand mainnt): wrap the three hottest pinned d3dx9_42.dll redist NT functions '
                         '(0x1800410c4 D3DXMatrixTranspose, 0x180225fd1 D3DXVec3Normalize, 0x180225e74 '
                         'D3DXMatrixMultiplyTranspose) and SkyrimSE.exe 0x1414e01e0 (world 3x4 constant upload '
                         'incl. its callee 0x1414abfb0) with exact native kernels from nt_mnfix64.h, live-gated at '
                         'runtime by SE64_MNFIX / the se64.mnfix run-dir file (default OFF; 1 = ordered TSO '
                         'accesses as the lifted body, 2 = fenced plain). Fail-closed SHA-256 pins on the '
                         'IAT-bound image (code + rip-relative constants); every wrapped target keeps its '
                         'verbatim nt_<addr>_orig fallback. Requires --extra-image d3dx9_42 with --redist-nt. '
                         'Default OFF = byte-identical output.')
    ap.add_argument('--jobs', type=int, default=8)
    args = ap.parse_args(argv)
    if args.write_header or args.check_header:
        text = header64((HERE / 'runtime.h').read_text())
        target = HERE / 'native_tier64.h'
        if args.check_header:
            return 0 if target.is_file() and target.read_text() == text else 1
        target.write_text(text)
        return 0
    return generate(args)


# Pinned GOG 1.6.1179.0 SHA-256 specs for --engfixes (zero private PE bytes in git).
# Each entry maps target entry VA -> (kernel_c_name, ((va, length, sha256_hex), ...)).
ENGFIXES_SPECS = {
    0x140cfaea0: (
        'se64_ef_job_find_best64',
        ((0x140cfaea0, 93, 'ac910b88b3ea3858bb5112e8cbc47440429644f4e5afc72318b737a727fcbf67'),),
    ),
    0x1402ff1a0: (
        'se64_ef_nitransform_mul64',
        ((0x1402ff1a0, 793, '60fdd03625921316d4fed583348c624a709937dfc8a96fa69b60cbc1a046745b'),),
    ),
    0x1401dffd0: (
        'se64_ef_lookup_form_by_id64',
        (
            (0x1401dffd0, 158, 'b05dfbb6fd0c04b86e39c58ec7ded07d284b867af824c4ddad949e206377b7f3'),
            (0x140cc9ea0, 110, '0377cebed50d9c2c4538790cf4fb4f378a57a3f4687fa5686ab727e186b2f1aa'),
            (0x140ccab80, 112, '5d1d40e086ec12d729f4f2d7ce58ee01690cc7a9015a93adadd896f79b40dbca'),
            (0x140ccae40, 5,   '95cd34517f0adc8f15b6acbafe7003341718f9b68707cf93365922bbd73c055b'),
            (0x1419a3920, 1024, '12f3e0576d447eb37b36d82ba0c1c5481b8f0d12fdc70347ce4a076b229d4c86'),
        ),
    ),
    0x140e2ac80: (
        'se64_ef_frustum_sphere_vis64',
        (
            (0x140e2ac80, 198, 'ff7302a5d228eb90985ecf4ea7c4700ebf3635d9822f05876e7ac077235f5de1'),
            (0x141ad4250, 4,   '6d58692645c9d1cfaf13541cbd258f86193ef63c2f1d38f6bbca9617372d7bd6'),
        ),
    ),
    0x1414abfb0: (
        'se64_ef_xform_to_shader_mat4_64',
        ((0x1414abfb0, 190, 'f6240ba42b0ba625b29f081b06a7b7a91e6f7a366e14c3472c67b946ff967251'),),
    ),
    0x140e0b530: (
        'se64_ef_aabb_frustum_vis64',
        ((0x140e0b530, 394, 'e478b6219383038e91bbbc13bbc7dffbe29b7831b61a78a45ebedcd60bfbf0ee'),),
    ),
    0x140bc4aa0: (
        'se64_ef_bone_quat_sync64',
        (
            (0x140bc4aa0, 599, '86269f643070477dee5ecf5f985159b5cdf705425289fc427cacbc11ec485c5a'),
            (0x141ad3990, 4,   'e00e5eb9444182f352323374ef4e08ebcb784725fdd4fd612d7730540b3e0c8c'),
        ),
    ),
    0x140d39ef0: (
        'se64_ef_nibound_update64',
        ((0x140d39ef0, 216, '570b7e41fa4daecd69592a60d793dbc489def996e0ec7f6839847d0835c24242'),),
    ),
    0x140d41930: (
        'se64_ef_cull_process64',
        (
            (0x140d41930, 273, '671d5872640145f9d2189cbed7f8337e13bf97b5d7e6623a7711665bf8e482df'),
            (0x141ad4250, 4,   '6d58692645c9d1cfaf13541cbd258f86193ef63c2f1d38f6bbca9617372d7bd6'),
        ),
    ),
    0x140bd67d0: (
        'se64_ef_local_to_model_pose64',
        (
            (0x140bd67d0, 368, '8f538b031838e3f5efbeb1067b0f2560a1cb69779f449560ce37808bfb2990d8'),
            (0x14193c240, 16,  'a6ce1aacec14bbe7ab00b829096288ff9e1d6580fe8be2e13e765224c1b325db'),
        ),
    ),
    0x14147c1b0: (
        'se64_ef_fade_update_dist64',
        (
            (0x14147c1b0, 283, '8ee8d0ccfc280ed174ad92cad90ad0fa8c458e2660f3b5202ad910569aa41c86'),
            (0x141ad3960, 4,   '5d96a77c55b4ac1eea2d77815396c4349292b85e3b07beaca6aff933e7ef8752'),
            (0x141ad3990, 4,   'e00e5eb9444182f352323374ef4e08ebcb784725fdd4fd612d7730540b3e0c8c'),
            (0x141aa72b0, 4,   '8ceb10facdbc1bb930cfd92ad6c106d0a81a009b8d08fee9c29179ce8479b9ab'),
            (0x14176a538, 4,   'c68830a25204a09f8e77aada6bc5807f607cccaaa0ebb2a7122d317584478a8b'),
        ),
    ),
    0x140d3bc70: (
        'se64_ef_nibound_merge64',
        (
            (0x140d3bc70, 314, '3fed9803d6a689a16a0d4d66c4150122203d1da24d963f4be7da191cc3debdc1'),
            (0x141ad397c, 4,   'd99e58435243d9fef9c88273b8d553b4fba4d0baf8009d29eae74fa99e0d9f57'),
        ),
    ),
    0x14147cb10: (
        'se64_ef_rpass_list_splice64',
        (
            (0x14147cb10, 51,  '8898c3161ee9161b23c701edecdf45efb8882ceec58880ffbbb04986c577e0ce'),
            (0x1414e9f10, 5,   'da6c72d1f9bafde8fe91dcadc604607478d1868634726305c7bac0878e83a5bd'),
        ),
    ),
    0x140a99d10: (
        'se64_ef_hk_crc32_write64',
        ((0x140a99d10, 190, '364f025823893a5be886ea327f7b129c294fac48e2038e7a42f780a88433b29d'),),
    ),
    0x140c3ab20: (
        'se64_ef_unpack_quat40_64',
        (
            (0x140c3ab20, 418, '4c1d04641824c96fc5b5810f4ed48d0dc2095f910d928c3c83c111f55bc8ede5'),
            (0x141997cc8, 4,   '90a15713a830b86ff74f2cf1100ae4d44df15e2b2f735d83f89c0dbecb920760'),
            (0x141ad3990, 4,   'e00e5eb9444182f352323374ef4e08ebcb784725fdd4fd612d7730540b3e0c8c'),
            (0x141ad4250, 16,  'df141773470ba96aff5d6e9264a0bd638c9c6f3bb7ad30881cf4db943b5dd021'),
        ),
    ),
}


# Pinned GOG 1.6.1179.0 SHA-256 specs for LZ4 / XXH32 / zlib 1.2.7 native kernels (nt_lz4zlib64.h).
# Activated alongside ENGFIXES_SPECS under --engfixes (runtime gate SE64_ENGFIXES=1, default OFF).
LZ4ZLIB_SPECS = {
    0x1415483e0: (
        'se64_lz_decompress_safe64',
        ((0x1415483e0, 768,  '8a6f743550cc10c83be61528439fd930c20af7b7184eda323730ebf0cceb8610'),),
    ),
    0x141549620: (
        'se64_lz_decompress_dict64',
        ((0x141549620, 2723, 'cb30783ed04b457ee6b9e2900848fcffc20becd288ec66422aac9c111a2ec4f1'),),
    ),
    0x141544e80: (
        'se64_lz_compress_fast_ext64',
        (
            (0x141544e80, 4091, 'f05e6f8603dfb7e0aec26cd641b083b26e9543326aca0ae7d005c860d439f84c'),
            (0x14154a500, 120,  'a7096cdf9320302affc50071979f9c63eb8ddd9198cc925aaaa6cfb3080bbd02'),
            (0x141546d30, 127,  'e63cf2628db6c727b71c54617c1d75795413285c2c942412620970c8ee247eee'),
        ),
    ),
    0x14154ce20: (
        'se64_lz_xxh32_update64',
        ((0x14154ce20, 391,  '2224a2efd3238a057f0f8350d9dda692d7b3aa0cfd08380c4b57d84c8da40762'),),
    ),
    0x140a83090: (
        'se64_lz_inflate_fast64',
        (
            (0x140a83090, 1286, '62eafa8c18edd1769147bb9089431d3744f748eff4333cbd649184ad20311ddd'),
            (0x1419390f0, 28,   '8c486ebdc0b7092f70e6ec802c5e5e5bdfd6de009b853a4d2c064c2883b3adc3'),
            (0x141939110, 22,   '7d2651a0fe2c494d754208002e65c4ccb00e9ec53a704803c27dd76a591f6a6c'),
            (0x141939128, 30,   '5c47ec40437901c516e8213bd44c9e6293a4d72ee4eda92bedc3830167ac985f'),
        ),
    ),
    0x140a81fb0: (
        'se64_lz_adler32_64',
        ((0x140a81fb0, 724,  'd2a500155abb055bccb8e0559207e49b5d8da242718194b01cb9240fb23dc1ed'),),
    ),
    0x140a82380: (
        'se64_lz_crc32_64',
        (
            (0x140a82380, 13,   '113f721ba02b4ce64311ad5a82fe83a23d21c575d6631989eb94ba2ef251fbb5'),
            (0x140a82590, 758,  '5438aeec5d84f0f722fa190cfe187632ba178a8331c425c24586924fd4b1be38'),
            (0x141939270, 4096, '2606aebba613b64d6300f15a1206b22fb405c96769e6377b4fef9a5ca0ab31fa'),
        ),
    ),
    0x140a82590: (
        'se64_lz_crc32_little64',
        (
            (0x140a82590, 758,  '5438aeec5d84f0f722fa190cfe187632ba178a8331c425c24586924fd4b1be38'),
            (0x141939270, 4096, '2606aebba613b64d6300f15a1206b22fb405c96769e6377b4fef9a5ca0ab31fa'),
        ),
    ),
    0x140a81de0: (
        'se64_lz_longest_match64',
        ((0x140a81de0, 451,  '22595595f81be1e8566a5dd65bb82aa37418ae328c4bb3e12366c378461a9364'),),
    ),
}


# Pinned d3dx9_42.dll (redist64.py sha256 1d6f5aa2...) SHA-256 specs for --mnfixes (strand mainnt).
# image name -> {impl VA -> (kernel dispatcher in nt_mnfix64.h, ((va, length, sha256_hex), ...))}.
# Ranges are read from the IAT-bound guest view (redist64.mapped_image law), zero private bytes in git.
MNFIX_REDIST_SPECS = {
    'd3dx9_42.dll': {
        0x1800410c4: (
            'se64_mf_d3dx_transpose64',
            ((0x1800410c4, 127, '225cafdaa00ffc121d96793f55cbe33fcec163e440311be5cd9099f5fee9495e'),),
        ),
        0x180225fd1: (
            'se64_mf_d3dx_vec3_normalize64',
            (
                (0x180225fd1, 133, 'b5e7e0c965d109930bba89350603d110c8b64b7b58d5102e9d0515b1f8715ad6'),
                (0x180002b78, 12,  '489cd25fac6778cce3ed03048ea94d561b77b7631d5dfb45f30d016f956134b3'),
            ),
        ),
        0x180225e74: (
            'se64_mf_d3dx_mul_transpose64',
            ((0x180225e74, 349, 'ebac1dedc08d02d0bab5b2e6ae50044521a2db5234c7c8bccb3027cd1392dded'),),
        ),
    },
}


# SkyrimSE.exe 1.6.1179 targets of --mnfixes: impl VA -> (kernel dispatcher, pins). The callee 0x1414abfb0 is
# pinned too (the kernel reproduces its exact access order and its XMM2 write-back).
MNFIX_MAIN_SPECS = {
    0x1414e01e0: (
        'se64_mf_world3x4_64',
        (
            (0x1414e01e0, 194, '30c7dabea8bfd5afdf0ac133d8332cd85930a045eb570a841902e91d88da2489'),
            (0x1414abfb0, 190, 'f6240ba42b0ba625b29f081b06a7b7a91e6f7a366e14c3472c67b946ff967251'),
        ),
    ),
    # BSCullingProcess ctor (0x140e29a20): 4096-iter private ring-buffer init loop (0x140e29adf..0x140e29b84)
    # SROA-safe scalar copies so &L never escapes!
    0x140e29a20: (
        {
            'mode': 'label_skip',
            'label_pc': 0x140e29adf,
            'skip_pc': 0x140e29b84,
            'inject': (
                '{int _mf=se64_mnfix_mode_c64(C);if(__builtin_expect(_mf!=0,0)){'
                'uint64_t _r0=L.r[0],_r1=L.r[1],_r2=L.r[2],_r5=L.r[5],_r6=L.r[6],_r8=L.r[8],_fl=L.flags;'
                'if(se64_mf_cullring_init64(L.r[3],L.r[6],L.r[14],_mf,&_r0,&_r1,&_r2,&_r5,&_r6,&_r8,&_fl)==0){'
                'L.r[0]=_r0;L.r[1]=_r1;L.r[2]=_r2;L.r[5]=_r5;L.r[6]=_r6;L.r[8]=_r8;L.flags=_fl;goto L_140e29b84;}}}'
            ),
        },
        (
            (0x140e29a20, 492, '9ec0c2c13e0a5c364673155d66da896f22b0eed7e7af4592153e7f40e8055fd4'),
            (0x140e29adf, 165, '83b03c12915415952dd1b3eac237b81c903d4ab9b2c920bcb55b043f024eca11'),
        ),
    ),
    # BSShader::SetupShader (0x14150d340): open-chained VS/PS hash-table lookups (0x14150d374..0x14150d402)
    # Wave 14: SROA-safe scalar copies so &L never escapes (fixes 11x stp q0,q0 frame zeroing!).
    0x14150d340: (
        {
            'mode': 'label_skip',
            'label_pc': 0x14150d374,
            'skip_pc': 0x14150d402,
            'inject': (
                '{int _mf=se64_mnfix_mode_c64(C);if(__builtin_expect(_mf!=0,0)){'
                'uint64_t _r7=L.r[7],_r3=L.r[3],_r11=L.r[11],_r2=L.r[2];'
                'if(se64_mf_bsshader_lookup64(L.r[10],L.r[1],(uint32_t)L.r[2],(uint32_t)L.r[6],'
                '(uint8_t)L.r[5],_mf,&_r7,&_r3,&_r11,&_r2)==0){'
                'L.r[7]=_r7;L.r[3]=_r3;L.r[11]=_r11;L.r[2]=_r2;goto L_14150d402;}}}'
            ),
        },
        (
            (0x14150d340, 273, 'e5efd29a30f40414634da61438f87bf11766c20ebc4e326b8d2e13477275e5a9'),
        ),
    ),
    # NiPlane::NiPlane(p0, p1, p2) (0x140d344d0): pure leaf 3-point plane construction (eFPS/frustum culling)
    0x140d344d0: (
        'se64_mf_niplane64',
        (
            (0x140d344d0, 310, '5af6f28e1cd164b9254774c59b4ae257909014eb69ba2515eff410144596ef68'),
            (0x141ad3918, 4,   '498983d3523edee13fe8f5185f80bc0741b90fa7e7b6298319e77da62cf744bb'),
            (0x141ad3990, 4,   'e00e5eb9444182f352323374ef4e08ebcb784725fdd4fd612d7730540b3e0c8c'),
        ),
    ),
    # BSCullingProcess::Clear (0x140e2a390): Loop A refcount decref (L_140e2a3d0) + Loop B O(chunks) drain (L_140e2a3fe)
    0x140e2a390: (
        {
            'mode': 'multi_label_skip',
            'sites': (
                {
                    'label_pc': 0x140e2a3d0,
                    'skip_pc': 0x140e2a3f8,
                    'inject': (
                        '{int _mf=se64_mnfix_mode_c64(C);if(__builtin_expect(_mf!=0,0)){'
                        'int _mfrc=se64_mf_cullring_decref64(_mf,&L.r[0],&L.r[1],&L.r[3],&L.r[7]);'
                        'if(__builtin_expect(_mfrc==0,1))goto L_140e2a3f8;'
                        'if(_mfrc==1)goto L_140e2a3e7;}}'
                    ),
                },
                {
                    'label_pc': 0x140e2a3fe,
                    'skip_pc': 0x140e2a4ed,
                    'inject': (
                        '{int _mf=se64_mnfix_mode_c64(C);if(__builtin_expect(_mf!=0,0)&&'
                        'se64_mf_cullring_drain64(L.r[6],L.r[5],_mf,&L.r[0],&L.r[1],&L.r[2],'
                        '&L.r[8],&L.r[9])==0)goto L_140e2a4ed;}'
                    ),
                },
            ),
        },
        (
            (0x140e2a390, 370, 'cec12cfdff83fc4487477d88250d52c0c58aabf85b5f457303bd83eb3f306242'),
            (0x140e2a3fe, 239, 'ef7dfae190d1fe9ec92b3e61571d7e03b21940ccc819366e1cecab7a786291b5'),
        ),
    ),
    # BSOcclusionPlane::UpdateWorldBounds (0x140e24ae0): pure leaf dirty-check + 4-corner quad update (12 callers)
    0x140e24ae0: (
        'se64_mf_occl_plane_update64',
        (
            (0x140e24ae0, 327, 'd9b1d558885c9722ebf896cfa0bce4cf002ead3d9e702030b00e673178d5a9d7'),
        ),
    ),
    # BSCullingProcess::BuildOcclusionFrustum (0x140e24dd0): Wave 10 full-function wrapper incl. UpdateWorldBounds + 5x NiPlane
    0x140e24dd0: (
        'se64_mf_occl_frustum_full64',
        (
            (0x140e24dd0, 712, 'f3651dc494c9a1f6d6d056847c8e47b433676650d73878278fb670e2b9a1bae9'),
            (0x140e24ae0, 327, 'd9b1d558885c9722ebf896cfa0bce4cf002ead3d9e702030b00e673178d5a9d7'),
            (0x140d344d0, 310, '5af6f28e1cd164b9254774c59b4ae257909014eb69ba2515eff410144596ef68'),
        ),
    ),
    # BSOcclusionPlane::GetFrustum (0x140e251a0): thin wrapper calling BuildOcclusionFrustum + returning self+0x50
    0x140e251a0: (
        'se64_mf_occl_frustum_ret64',
        (
            (0x140e251a0, 24,  '8c9118e33b665621fcecc262c4141d0984b05d285d22dc3ac13293848262da04'),
            (0x140e24dd0, 712, 'f3651dc494c9a1f6d6d056847c8e47b433676650d73878278fb670e2b9a1bae9'),
            (0x140e24ae0, 327, 'd9b1d558885c9722ebf896cfa0bce4cf002ead3d9e702030b00e673178d5a9d7'),
            (0x140d344d0, 310, '5af6f28e1cd164b9254774c59b4ae257909014eb69ba2515eff410144596ef68'),
        ),
    ),
    # NiTransform::GetInverseMatrix4x4 (0x140e1b440): pure leaf 4x4 inverse transform matrix (main + culling workers)
    0x140e1b440: (
        'se64_mf_nitransform_invert64',
        (
            (0x140e1b440, 664, 'a7d3abf2e52ec18ef2241ca9a480ed57dcad173ffcc48395025048dc961ffe70'),
            (0x141ad3990, 4,   'e00e5eb9444182f352323374ef4e08ebcb784725fdd4fd612d7730540b3e0c8c'),
            (0x141ad4250, 4,   '6d58692645c9d1cfaf13541cbd258f86193ef63c2f1d38f6bbca9617372d7bd6'),
        ),
    ),
    # BSCompoundFrustum::TestBound (0x140e33ad0): pure leaf frustum/occlusion tree walk (5.93% of all 6 BSJobs workers!)
    0x140e33ad0: (
        'se64_mf_cull_test_bound64',
        (
            (0x140e33ad0, 552, '76de87ad2f229dfc741333f58503c2f481423bf318317436998d898ed25d81fa'),
            (0x141ad4250, 4,   '6d58692645c9d1cfaf13541cbd258f86193ef63c2f1d38f6bbca9617372d7bd6'),
        ),
    ),
    # Wave 19+61: BSCullingProcess::Process2 (0x140e29db0, u58) — fused zero-ABI native culling walker!
    0x140e29db0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_bscull_process2_w61_64(C,_mf,nt_140e29db0_orig,nt_140e2a300,nt_140e2a290,nt_140e2b190,nt_140d41930,nt_140d1fce0,nt_140d1df90,nt_140d39950,nt_14147b200,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e29db0, 747, 'cf09e4a50a3d4408e7421ca9014e5d2c9cd5c1afc15fc311373ed7655127ba37'),
            (0x140e35510, 66,  'afaca6f4522924120aa9ca53e70450c19160d07d46831e6d1ff60d84b56f9bbc'),
            (0x140e35560, 67,  '44be2df8546b9f42529fa4e37beb19897c752ab693c82a5848a55c5d39aedbbc'),
        ),
    ),
    # BSTLocklessQueue::Pop (0x140e2b2b0): lock-free 8192-slot culling queue pop (called from 0x140e2a300 + workers)
    0x140e2b2b0: (
        'se64_mf_cullring_pop64',
        (
            (0x140e2b2b0, 192, 'aa53e078e747ab8a0638adcc033c49e8258a4fbf52033d7932a8a663242e9968'),
        ),
    ),
    # BSTLocklessQueue::Push (0x140e2b190): standalone lock-free 8192-slot culling queue push
    0x140e2b190: (
        'se64_mf_cullring_push64',
        (
            (0x140e2b190, 200, '50f5f496086a42ab76f740ef879d2383e5acaf6c5ce675b272740fdf5f3bdd4e'),
        ),
    ),
    # Wave 19: BSCullingProcess::AppendVirtual (0x140e2a300, 1.04% Main, nt_unit_0058.c)
    # Full-function frameless wrapper eliminating SeNt L + 176B frame + nested Pop call.
    0x140e2a300: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_bscull_append_virt64(C,_mf,nt_140e2b190,nt_lookup_fast64)',
        },
        (
            (0x140e2a300, 128, '3361fde7c43579a1ed49261c5470c278ecf615a0806c13b5847797829a05454e'),
            (0x140e2b190, 200, '50f5f496086a42ab76f740ef879d2383e5acaf6c5ce675b272740fdf5f3bdd4e'),
        ),
    ),
    # NiFrustumPlanes::TestAABB (0x140e0b6c0): pure leaf 6-plane AABB frustum test (1.34% Main)
    0x140e0b6c0: (
        'se64_mf_aabb_frustum64',
        (
            (0x140e0b6c0, 163, 'd440d8d9225ef7176f358dd524cff1b9bdb45614b6ab3610898732c691a55d6b'),
            (0x1417753d0, 4,   'a2c70538651a7e9296b097e8c3dfc1b195a945802ffe45aa471868fba6f1042e'),
        ),
    ),
    # BSShadowLight::CheckBound (0x14150aae0): shadow light sphere distance check (1.54% Main)
    0x14150aae0: (
        'se64_mf_shadow_check_bound64',
        (
            (0x14150aae0, 221, '30524407c482835e64d2deaf611b07918b96294f89d6a8a4c310fe37c75b3d58'),
        ),
    ),
    # BSShadowLight::AccumulateShadowCaster (0x14150b680): recursive scenegraph shadow walk (4.80% Main!)
    0x14150b680: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_shadow_accum64(C,_mf,nt_14150b680_orig,nt_140e15e80,nt_14150a7d0)',
        },
        (
            (0x14150b680, 542, 'e9ea945a90e9499e9fb4b86752acfdd41e4f44d4b222b7441ed9889542c1e239'),
        ),
    ),
    # Wave 15: Zero-barrier NiTransform->WorldMat4 (0x1414abfb0, 1.76% Main, nt_unit_0085.c)
    0x1414abfb0: (
        'se64_mf_world_mat4_64',
        (
            (0x1414abfb0, 190, 'f6240ba42b0ba625b29f081b06a7b7a91e6f7a366e14c3472c67b946ff967251'),
        ),
    ),
    # Wave 15: BSTArray::Allocate fast path (0x140cc8350, 0.68% Main, nt_unit_0052.c)
    0x140cc8350: (
        'se64_mf_bstarray_alloc64',
        (
            (0x140cc8350, 129, '5ec1ddbabf0b97d492fb05fe0df9234b16a1617da562a4764338f6b66d9c38ab'),
        ),
    ),
    # Wave 15: NiAVObject::UpdateWorldData leaf fast path (0x140d28f60, 1.22% Workers, nt_unit_0054.c)
    0x140d28f60: (
        'se64_mf_niav_update_world64',
        (
            (0x140d28f60, 592, 'b525e8ceff5a255611d4c7547b7df176c45dfbb0867f8167a849d2dfd6452aed'),
            (0x140d32c50, 226, '11db7aabef67fdb269007a5145730b6acd40b7b744a2cf0f3b05dfca21b5a554'),
            (0x1402ff1a0, 375, 'aac8a2796516bf18e0d1023b7b2a8178d5121c1951f21e36c5493e5c6956d86d'),
            (0x141ad3990, 4,   'e00e5eb9444182f352323374ef4e08ebcb784725fdd4fd612d7730540b3e0c8c'),
            (0x1417b0d98, 8,   '244daf676b076b34d5be3f723196f6a9a2fa7e81a05c781394a14fa645e1d6d8'),
        ),
    ),
    # Wave 15: NiAVObject::OnVisible (0x140d1df90, 0.52% Main, nt_unit_0054.c)
    0x140d1df90: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_niav_onvisible64(C,_mf,nt_140e29db0)',
        },
        (
            (0x140d1df90, 29, '9aac227e3aae49f67a5109b5905e3c7e195cf41f85d5604a8505d4c23ef60ff1'),
        ),
    ),
    # Wave 15+62: NiNode::OnVisible (0x140d1fce0, u54) — reuses active TLS W directly!
    0x140d1fce0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_ninode_onvisible_w62_64(C,_mf,nt_140e29db0,nt_140d1df90)',
        },
        (
            (0x140d1fce0, 144, '8f433d33358963c2a033049a550ce4672fadd95c09b251efe380359b9c1cbdad'),
        ),
    ),
    # Wave 15/16/61: NiCullingProcess::Process fused direct walker (0x140d41930, 4.85% Main, nt_unit_0054.c)
    0x140d41930: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_cull_process_w61_64(C,_mf,nt_140d1fce0,nt_140d1df90,nt_140d39950,nt_140e2a300,nt_140e2a290,nt_140e2b190,nt_14147b200,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140d41930, 273, '671d5872640145f9d2189cbed7f8337e13bf97b5d7e6623a7711665bf8e482df'),
            (0x140d1dfc0, 3,   'b6cbececf1b07e74f37d57710c68c31f0b92cb08d51093252b321b07542e177b'),
        ),
    ),
    # Wave 16: JobQueue::FindBestJob (0x140cfaea0, 3.10% Workers, nt_unit_0053.c)
    0x140cfaea0: (
        'se64_mf_job_find_best64',
        (
            (0x140cfaea0, 93, 'ac910b88b3ea3858bb5112e8cbc47440429644f4e5afc72318b737a727fcbf67'),
        ),
    ),
    # Wave 17: BSCullingProcess::TestBaseVisibility3 (0x140e2ac80, 1.03% Workers, nt_unit_0058.c)
    0x140e2ac80: (
        'se64_mf_frustum_sphere_vis64',
        (
            (0x140e2ac80, 198, 'ff7302a5d228eb90985ecf4ea7c4700ebf3635d9822f05876e7ac077235f5de1'),
        ),
    ),
    # Wave 19+47: BSJobs::JobList::RunJobs full native loop (0x140cf91d0, 1.91% Workers, nt_unit_0053.c)
    0x140cf91d0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_joblist_run_full64(C,_mf,nt_lookup_fast64,se64_nt_import64(2u),se64_mf_nt_se_call64)',
        },
        (
            (0x140cf91d0, 513, '8e110c70d5529964cc2316d9d11ceafff9a0711fcb74680f1aef0c6de8b0e17b'),
        ),
    ),
    # Wave 21: BSBatchRenderer::RenderPassSetup (0x1414f6d60, 0.54% Main, nt_unit_0087.c)
    0x1414f6d60: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_render_pass_setup64(C,_mf,nt_lookup_fast64)',
        },
        (
            (0x1414f6d60, 164, '6533ae5d4b9db2d031e608517531b5dc3bc2a0fa5612ff03f14fa4edb31360b4'),
        ),
    ),
    # Wave 21: BSMultiBoundShape::OcclTestShape (0x140e21570, 0.60% Main + Workers, nt_unit_0058.c)
    0x140e21570: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_occl_test_shape64(C,_mf,nt_140e251a0,nt_lookup_fast64)',
        },
        (
            (0x140e21570, 296, '3cee24984ad04e4ec63783276ebc6abca423ef9f120c5547193c9b1ad1550cc9'),
        ),
    ),
    # Wave 21: BSMultiBoundNode::TestOcclusion (0x1414a5e60, 0.58% Main + Workers, nt_unit_0085.c)
    0x1414a5e60: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_mb_test_occl64(C,_mf,nt_140e21570,nt_lookup_fast64)',
        },
        (
            (0x1414a5e60, 277, 'b5310b935a6d6aab95655c3d6cacc1f343a94b25ac86b120124b5a4670542bee'),
        ),
    ),
    # Wave 30: BSGeometry::OnVisible zero-dmb (0x140d39950, 1.06% Main, nt_unit_0054.c)
    0x140d39950: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_bsgeom_onvis64(C,_mf,nt_140e2a300,nt_lookup_fast64)',
        },
        (
            (0x140d39950, 102, 'c47b3f0a721f225b1353c77f553a7df51846c8dc66b619776817bcdd46a069c4'),
        ),
    ),
    # Wave 30+41: BSGraphics::Renderer::CommitState + m0 DS/RS/Blend/IL/Topo batching (0x140e4d070, u58)
    0x140e4d070: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_commit_state64(C,_mf,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e4d070, 1746, '60667487279baa342ee04c487d657e4f02084643a319569e89e7dc7f15ceec38'),
            (0x140cc9f20, 198, '7fb0639a543f54afed0ed4ebdfaafecf7cfc80c855ed8610d9adbf8ba7f1729b'),
        ),
    ),
    # Wave 30: BSSegmentedTriShape::OnVisible (0x140e1fea0, 0.70% Main, nt_unit_0058.c)
    0x140e1fea0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_seg_onvis64(C,_mf,nt_140d39950,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e1fea0, 497, 'f6dcd51d472a8b13d84627917e577da51432f3da2afda79482439ee22a1d63a2'),
        ),
    ),
    # Wave 30: BSUtilityShader::SetupMaterial (0x1414fbad0, 1.07% Main, nt_unit_0087.c)
    0x1414fbad0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_util_setup_mat64(C,_mf,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414fbad0, 965, 'd4ae551834259f263150434c77d67b67be32d5ea74ab14d51c0ff053e5275a32'),
        ),
    ),
    # Wave 31: Fused World/PrevWorld/WVP VS CB upload (0x1414edf60, ~1.8% Main, nt_unit_0086.c)
    0x1414edf60: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_world_vscb_setup64(C,_mf,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414edf60, 398, '2bbbc8daa6812f2043c888662f0b92817225602fe8af788e66b735e3cb26ca7f'),
            (0x14153e022, 6, 'bf6965510da3234fafb6a9ff3484f268ad3a482b04e4720615744c4c582b8894'),
            (0x14153e046, 6, '3c1e52c7c676196d86facfadffd29ee73c436cdac4bae70c315917951f3e87e1'),
        ),
    ),
    # Wave 32: BSLightingShader::SetupMaterial (0x1414dd380, 1.07% Main, nt_unit_0086.c)
    0x1414dd380: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_lighting_setup_mat64(C,_mf,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414dd380, 3344, '000fdd2eb0cd8f464b063a09be825138c53a87f58a2a50798c28e768922b7a70'),
            (0x1414e14d0, 94, '80792ca4cb92f5bb9e08e9147693ea992337c691e22254566d5ad401ce860a9e'),
        ),
    ),
    # Wave 33+58: BSUtilityShader::SetupGeometry (0x1414fbeb0, 1.49% Main, nt_unit_0087.c) + shadow-mask 0x01e00000
    0x1414fbeb0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_util_setup_geom_sm64(C,_mf,nt_1414fcb20,nt_1414fcda0,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414fbeb0, 3176, 'fa26765f01d9211d266adc286c59f70175aab93d6f32c31fb8baa61622b4f415'),
            (0x1414e9ef0, 12, '09709bb415feef957e5b06dd4e4d5ef9a61e8a8277aa62d8f7061354d554a98a'),
            (0x140e4c8b0, 63, '48c0cea59cbd65fa4cf0579bf524b76bb7b6d6f53edad3440107230c447d6887'),
        ),
    ),
    # Wave 37: BSLightingShader::SetupGeometry full_wrap_expr (0x1414de0b0, 2.95% Main, nt_unit_0086.c)
    0x1414de0b0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_lsh_setup_geom64(C,_mf,nt_140e1b440,nt_1414e06c0,nt_1414e1130,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414de0b0, 4996, 'ec7907f47e6e07bdcadff0416ef800b934444e7e268a405acf4aee2275f2ed23'),
            (0x1414e01e0, 194, '30c7dabea8bfd5afdf0ac133d8332cd85930a045eb570a841902e91d88da2489'),
            (0x1414abfb0, 190, 'f6240ba42b0ba625b29f081b06a7b7a91e6f7a366e14c3472c67b946ff967251'),
            (0x141481bc0, 8, '7b78fcbe50aa57eae4903b6b2941924eec6dd8afaaf79470fd5b71d0ce983717'),
            (0x140e55610, 23, '29c9caa8b075899b34c99b36596522c7d4fb940301af0993b8e438d5c0592bcf'),
        ),
    ),
    # Wave 35+36+42+43: Mega-Fused BSRenderPass::Render (alpha-test inline + K53/K42/K40 Unmap+CB + K37 + K54 in ONE batch trip, u87)
    0x1414f4e30: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_renderpass_render_fused64(C,_mf,nt_1414f6d60,nt_1414f3b40,nt_1414dd380,nt_1414de0b0,nt_1414df440,nt_1414fbad0,nt_1414fbeb0,nt_1414fd460,nt_1414edf60,nt_140e4d070,nt_140e1b440,nt_1414e06c0,nt_1414e1130,nt_1414fcb20,nt_1414fcda0,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414f4e30, 865, '20538bdcd9c06d28ccdbec28fdac2e7b29a5a05881cb64dab3fc8ab89408982d'),
            (0x1414f6d60, 164, '6533ae5d4b9db2d031e608517531b5dc3bc2a0fa5612ff03f14fa4edb31360b4'),
        ),
    ),
    # Wave 35: BSShader::BindVertexAndPixelShader (0x14150d340, 0.53% Main, nt_unit_0087.c)
    0x14150d340: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_bind_vs_ps64(C,_mf,se64_mf_nt_bridge_call64)',
        },
        (
            (0x14150d340, 273, 'e5efd29a30f40414634da61438f87bf11766c20ebc4e326b8d2e13477275e5a9'),
            (0x140e4c170, 41, 'cccc4b00ef2b48de0451440d4e49dea9ba83fd8cbd1dd974ea5a8a8d948dfc5a'),
            (0x140e4c520, 36, 'e957ed8974c44336fcb81ac65e93cd0ed80f45377835438d5b3fb0feadc605a2'),
        ),
    ),
    # Wave 35->47: 0x1414b3b00 superseded by K72 se64_mf_reg_obj_shader64 below
    # Wave 35->65: 0x14147c880 superseded by K99 se64_mf_rpass_list_clear64 below (inlines 0x1414ea410 lockless ring!)
    # Wave 36: BSLightingShaderProperty::GetRenderPasses (0x1414b00d0, 1.84% Main, nt_unit_0086.c)
    0x1414b00d0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_lsh_get_render_passes64(C,_mf,nt_14147c880)',
        },
        (
            (0x1414b00d0, 2757, '588a5f9d467dd99ef788fa9b5dc5a920f6f6ff59b96580b6488c16255af30ad0'),
            (0x14147cb10, 51, '8898c3161ee9161b23c701edecdf45efb8882ceec58880ffbbb04986c577e0ce'),
            (0x1414e9f10, 5, 'da6c72d1f9bafde8fe91dcadc604607478d1868634726305c7bac0878e83a5bd'),
            (0x141ad3990, 4, 'e00e5eb9444182f352323374ef4e08ebcb784725fdd4fd612d7730540b3e0c8c'),
        ),
    ),
    # Wave 36: ShadowSceneNode::UpdateTreeLights (0x1414a4290, 0.51% Main, nt_unit_0085.c)
    0x1414a4290: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_update_tree_lights64(C,_mf,nt_14150a7d0,nt_1414fdf10,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414a4290, 482, '0a8ed7c964cdbf63e98c28f3c001e777a40515c1b7c162ec63726b984700e163'),
            (0x1414fdf00, 8, 'ce6f7d0bc1641be579596b625873396d66b785cb9fa706329b3da74d74655a69'),
        ),
    ),
    # Wave 36->65: 0x1414a4060 superseded by K98 se64_mf_geom_assign_lights64 below (inlines 0x14150aae0!)
    # Wave 37: BSTScatterTable<uint32, uint32>::insert (0x1414f6660, 1.29% Main, nt_unit_0087.c)
    0x1414f6660: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_batch_map_insert64(C,_mf)',
        },
        (
            (0x1414f6660, 373, '5307accd403578a6d0eb4627194bdbf89395f073ff727806fff23bef2809df91'),
        ),
    ),
    # Wave 37: BSShaderAccumulator::AddRenderPass steady-state hit (0x1414f5800, 0.73% Main, nt_unit_0087.c)
    0x1414f5800: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_accum_add_pass64(C,_mf)',
        },
        (
            (0x1414f5800, 1107, '700ddfc720ab4be59c15bfef3353a2940e82798d793b95bee28d2ba5338a2113'),
            (0x1414f6660, 373, '5307accd403578a6d0eb4627194bdbf89395f073ff727806fff23bef2809df91'),
        ),
    ),
    # Wave 39: BSGraphics::Renderer::DrawIndexed with fused IB+VB0+DrawIndexed batch (0x140e47f60, 0.71% Main, nt_unit_0058.c)
    0x140e47f60: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_draw_indexed64(C,_mf,nt_140e4d070,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e47f60, 237, '01e461a1059b75588049821b218b2dcb438dd61a77d9463332eeb90d695279f1'),
        ),
    ),
    # Wave 39: BSBatchRenderer::RegisterPass fused with K52 steady-state hit (0x1414f3a90, 0.44%+1.03% Main, nt_unit_0087.c)
    0x1414f3a90: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_batch_reg_pass64(C,_mf)',
        },
        (
            (0x1414f3a90, 170, '125c93e327611e87a0775464ab2ed6560c9e107e43d22821f27bb584ac736f4c'),
            (0x1414f5800, 1107, '700ddfc720ab4be59c15bfef3353a2940e82798d793b95bee28d2ba5338a2113'),
        ),
    ),
    # Wave 39->47: 0x1414b31e0 superseded by K73 se64_mf_reg_obj_inner64 below
    # Wave 40: BSLightingShader::SetupPointLights pure leaf (0x1414e06c0, 0.62% Main, nt_unit_0086.c)
    0x1414e06c0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_lsh_point_lights64(C,_mf)',
        },
        (
            (0x1414e06c0, 627, '06e21dc5d676a0f536ee6da4de5b0c4557f0d305c58ae1a053613088b89f9304'),
            (0x1414e1ba0, 14, '5514fd3a5370fa9ae9b8025ad3ed95d7a47beae9940bae5295871f3e83a5eb62'),
            (0x14153e04c, 6, '60fcb48fc27f5136c25c63b4620e760370c76992bdddf2c5b73e30c017fa65c4'),
        ),
    ),
    # Wave 40: BSCullingProcess::Append steady-state leaf (0x140e2a290, 0.48% Main, nt_unit_0058.c)
    0x140e2a290: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_cull_append64(C,_mf)',
        },
        (
            (0x140e2a290, 106, '81865ec47dd60ef01cbac9f1c661f1fe85f6bd851fecce17532f052deb854cdb'),
            (0x140cc8350, 129, '5ec1ddbabf0b97d492fb05fe0df9234b16a1617da562a4764338f6b66d9c38ab'),
        ),
    ),
    # Wave 40: NiAlphaAccumulator::SortObjectsByDepth iterative leaf quicksort (0x140d51920, 0.46% Main, nt_unit_0055.c)
    0x140d51920: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_alpha_depth_sort64(C,_mf)',
        },
        (
            (0x140d51920, 346, '5037bb61969de441ac4c6b2c928e10f15ddb845c14f171906d572bb589e83988'),
        ),
    ),
    # Wave 41: BSRenderPass::Draw BSTriShape fast-path direct to K54 (0x1414f3b40, 1.27% Main, nt_unit_0087.c)
    0x1414f3b40: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_renderpass_draw64(C,_mf,nt_140e47f60)',
        },
        (
            (0x1414f3b40, 1895, '9d50d5c41e45e1f7ac706d49b49ef4bf940975175288b1965137dddd33b9fce1'),
            (0x1414f42a8, 52, '6d9f61c15a1c5e2ad97d88cdb6635e72f6f03028934872e95b3be3368f9ae77a'),
        ),
    ),
    # Wave 41: BSJobs::JobQueue::AdvanceTail lock-free leaf CAS loop (0x140cfae20, Workers, nt_unit_0053.c)
    0x140cfae20: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_jobq_advance_tail64(C,_mf)',
        },
        (
            (0x140cfae20, 114, '511469b724468cf2009384cbf92af463f9d0b85f6d2bc1a4390f9acfbc9ac768'),
        ),
    ),
    # Wave 45: Full-function native BSJobs::JobList::WorkerThreadLoop (0x140cf9510, 7.13% + 3.28% Workers, u53)
    0x140cf9510: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_worker_loop64(C,_mf,nt_140cf91d0,se64_nt_import64(2u),se64_nt_import64(72u),se64_nt_import64(130u),se64_mf_nt_se_call64)',
        },
        (
            (0x140cf9510, 1680, 'a6ac3b9b2e13573a1e9d1433693cd6f07e3bd90e314eb5bf7746337946722806'),
        ),
    ),
    # Wave 45: Native NiSkinInstance::UpdateSkinMatrices (0x140e51a90, 0.56% Main, u59)
    0x140e51a90: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_skin_update64(C,_mf,se64_nt_import64(38u),se64_nt_import64(37u),se64_mf_nt_se_call64)',
        },
        (
            (0x140e51a90, 1166, '5fc54dba516cc6590a5bce52975ebcfac5e026345c2ce95a1d5b034e3f6e953a'),
        ),
    ),
    # Wave 42+51: BSBatchRenderer::RenderPassList fused directly with K44 step (0x1414f4a30, u87)
    0x1414f4a30: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_render_pass_list_fused64(C,_mf,nt_1414f4e30,nt_1414f4780,nt_1414f6d60,nt_1414f3b40,nt_1414dd380,nt_1414de0b0,nt_1414df440,nt_1414fbad0,nt_1414fbeb0,nt_1414fd460,nt_1414edf60,nt_140e4d070,nt_140e1b440,nt_1414e06c0,nt_1414e1130,nt_1414fcb20,nt_1414fcda0,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414f4a30, 872, '9445ca76f9264a6c332c0f238d1cbe286d6ebdf0bee380ae69443f94ab78f874'),
        ),
    ),
    # Wave 49: BSLightingShader::RestoreGeometry native leaf (0x1414df440, u86; also inlined in K44)
    0x1414df440: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_lsh_restore_geom64(C,_mf)',
        },
        (
            (0x1414df440, 173, 'cfa854bb834e920a374cc4c341530b32f3c5c960b1865e0e226c05f0044ddfd6'),
        ),
    ),
    # Wave 49: BSUtilityShader::RestoreGeometry native leaf (0x1414fd460, u87; also inlined in K44)
    0x1414fd460: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_util_restore_geom64(C,_mf)',
        },
        (
            (0x1414fd460, 203, '452cfa57bd55b70ce4a43634215be5c51803ac8451b9ae34beabddb1c2bda1e9'),
        ),
    ),
    # Wave 49: BSFadeNode visibility/fade check (0x1402cfd90, 1.05% Workers, u10)
    0x1402cfd90: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_fade_vis_check64(C,_mf,nt_14147b200,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1402cfd90, 340, '4467cb8ab8f87dbd5b7dcb6a04af254253cf868cb4e025fdfe2eb9eded32185d'),
        ),
    ),
    # Wave 49: ProcessLists actor update worker loop (0x14076b3c0, 2.44% Workers, u30)
    0x14076b3c0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_process_actors_loop64(C,_mf,nt_140261c70,nt_1406694e0,nt_1407707f0,nt_140ccbd00,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x14076b3c0, 843, 'f626e210312d6821c9a03231a2c0096c526d070122aad78b37072aba503ec30d'),
        ),
    ),
    # Wave 52 (mn48): Worker critical-path kernels K67..K71 (u52, u54, u56, u87)
    0x140cc8350: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_bump_idx64(C,_mf)',
        },
        (
            (0x140cc8350, 129, '5ec1ddbabf0b97d492fb05fe0df9234b16a1617da562a4764338f6b66d9c38ab'),
        ),
    ),
    0x140d356a0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_compute_scaled_time64(C,_mf)',
        },
        (
            (0x140d356a0, 523, 'c2d17f23cef2dba025c5089efce4fb6563b7abaf27bab42dc224ba5fd250171d'),
        ),
    ),
    0x140dab7a0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_floatkey_interp64(C,_mf,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140dab7a0, 432, 'a0af3fc22a3b999068cd3047971d03c1da57b6430333c11158551cedafde1a75'),
        ),
    ),
    0x141510100: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_shader_float_ctrl_upd64(C,_mf,nt_140d356a0,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x141510100, 342, '30897580d7e60661d68f5b656ad55e8bebabb7074b2366661ceb6190766485b0'),
        ),
    ),
    0x140d1dc10: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_niav_update_ctrls64(C,_mf,nt_141510100,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140d1dc10, 218, '56f815c93fc871f5f2e1e6f333124244619be033b79480b9edccd13106439ad4'),
        ),
    ),
    # Wave 53+70 (mn49->mn68): K72/K73 fused C chain 0x1414b31e0 -> 0x1414b3b00 -> 0x1414b00d0 (all in u86)
    0x1414b3b00: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_reg_obj_shader_fused64(C,_mf,nt_1414b00d0,nt_1414f6100,nt_14147c880,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414b3b00, 294, '2b44ca5df7bf6acd355ce3359faff3761eb4b96c4b0e36be2e7b89cdb62a360f'),
        ),
    ),
    0x1414b31e0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_reg_obj_inner_fused64(C,_mf,nt_1414b3b00,nt_1414b00d0,nt_1414f6100,nt_14147c880,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414b31e0, 249, '385b70efe425d0c12ce54d4633eda3e8de056e49dd947fc37c54a036bc4598f8'),
        ),
    ),
    0x140e2a290: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_cull_append_geom64(C,_mf)',
        },
        (
            (0x140e2a290, 106, '81865ec47dd60ef01cbac9f1c661f1fe85f6bd851fecce17532f052deb854cdb'),
        ),
    ),
    0x14021cd70: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_bstarr_push_ptr64(C,_mf)',
        },
        (
            (0x14021cd70, 102, '9df4cbd5bc587eade3c2d51804a431c71a6fd08e41db6e7fdb7ef68200d55453'),
        ),
    ),
    0x140e2a300: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_cull_append_virt64(C,_mf,nt_140e2a290,nt_140e2b2b0,nt_140e2b190,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e2a300, 128, '3361fde7c43579a1ed49261c5470c278ecf615a0806c13b5847797829a05454e'),
        ),
    ),
    0x140d1f6a0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_ninode_upd_down64(C,_mf,nt_141510100,nt_140d28f60,nt_140d1f6a0,nt_140d1dc10,nt_140d3bc70,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140d1f6a0, 591, 'a35982c29d834645eb80bc3cb64fca1a961ee2d6df26980ba33a8632192a2a3f'),
        ),
    ),
    0x14147b200: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_fade_update64(C,_mf,nt_14147c1b0,nt_14147b4d0,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x14147b200, 703, 'd0302e78c51a1532a1b1d5b4e342b6644152f5372e58a241b97557552b745959'),
        ),
    ),
    0x14076b3c0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_proc_update_high64(C,_mf,nt_140261c70,nt_14069e900,nt_1406358b0,nt_1406d8f40,nt_1406694e0,nt_1407707f0,nt_140ccbd00,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x14076b3c0, 843, 'f626e210312d6821c9a03231a2c0096c526d070122aad78b37072aba503ec30d'),
        ),
    ),
    # Wave 55 (mn51): K80..K83 (u20, u54, u19)
    0x140512490: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_quad_cross_test64(C,_mf)',
        },
        (
            (0x140512490, 270, 'f7778dcb2d67662d27d3e08f64175296b5cdb69926c5357367ec12b13eb05112'),
        ),
    ),
    0x140d1f4f0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_ninode_upd_sel_down64(C,_mf,nt_140d3bc70,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140d1f4f0, 419, 'a7b285569d156cc6a45ecd495af840364216c535e9a87c19407ccb66a25bf4e5'),
        ),
    ),
    0x140d46c20: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_skin_upd_bound64(C,_mf,nt_140d39ef0,nt_140d3bc70,nt_1406ad780,nt_1402ff1a0,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140d46c20, 790, '8142de493b628f9093e321d019197921b9dd442040b2dfd2a375bbfeafd02771'),
        ),
    ),
    0x140504130: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_lod_fade_refs64(C,_mf,nt_1401dffd0,nt_140e1ad80,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140504130, 709, 'c6ab7c70cbb2fb5e549987ac3d7b41c0c43ecdc0ccc1b331ddead120eb244f35'),
        ),
    ),
    # Wave 56 (mn54): K84 NiAVObject::UpdateObjectControllers (u54) + K85 NiFloatInterpolator Hermite (u56)
    0x140d39770: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_niav_update_obj_ctrls64(C,_mf,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140d39770, 99, '21c11f7dc8a415683178a4ffc23bb554d07e5a30fe7e23cf6792783793812ba8'),
        ),
    ),
    0x140dcab50: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_float_hermite_interp64(C,_mf)',
        },
        (
            (0x140dcab50, 52,  '3751dcb1eac0fbdb2cc66dcded5a4d6e1e206dddfaed57e3cfce56a0a580ca6b'),
            (0x140dd52d0, 106, '7e10bf1b38ff3f40fdfdb46c84f171f11082d685219698a9bf1f95fcf0e220d9'),
            (0x141ad39c8, 4,   'ea2845900b5856c9bf354b1aa9761b5aa6888e5ed61738fe9579ca42bc0f6054'),
        ),
    ),
    # Wave 57 (mn55): K86 0x140656f30 Worker spinlock + 2-hashtable lookup (u25)
    0x140656f30: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_proc_ref_lock_lookup64(C,_mf,nt_14065c1b0,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140656f30, 777, '6bf8129a0069570c432d4a947eb04d3376c8f8e4e7a2becbdbb931a762d932f8'),
        ),
    ),
    # Wave 60 (mn58): K87..K91 Main RenderPassCache + RenderPassList + DepthPasses + CullProcessArray
    0x1414ea790: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_rpass_free_queued64(C,_mf,nt_1414ea9f0,nt_1414ea920,se64_nt_import64(132u),se64_nt_import64(136u),se64_mf_nt_se_call64)',
        },
        (
            (0x1414ea790, 363, '9b1240faafb0fae9d387a24b417cd2f41fd5b3043f1040193db77214de6829cc'),
        ),
    ),
    0x1414f2860: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_rpasslist_add64(C,_mf,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414f2860, 277, '134b7afb55389c0a928a59f97ab9c8380f33e9445c4cc1df977d10f878a046a8'),
        ),
    ),
    0x1414ea310: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_rpass_alloc64(C,_mf)',
        },
        (
            (0x1414ea310, 249, 'f0ad65e05de0b7a72a206a7f0e989c865d00f53b06af600e1abc743a40b853d7'),
        ),
    ),
    0x1414b0df0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_lsh_get_depth_passes64(C,_mf,nt_14147c880,nt_14147c970)',
        },
        (
            (0x1414b0df0, 474, '754b4ed73ebb72750bf0b518c0894a3e5381c0249eb7f57b76f6b662524f24b9'),
        ),
    ),
    0x140e2a990: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_cull_process_array_w61_64(C,_mf,nt_140cf8490,nt_140cf80d0,nt_140cf84a0,nt_140cf8210,nt_140e29db0_orig,nt_140e2a300,nt_140e2a290,nt_140e2b190,nt_140d41930,nt_140d1fce0,nt_140d1df90,nt_140d39950,nt_14147b200,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e2a990, 370, 'ef03a992cebdb7345e6911170ea8c2927f87a1c44d7b353e79093381ff801494'),
        ),
    ),
    # Wave 61 (mn59): K92/K93 16384-slot RenderPassCache lockless ring push/pop (0.48% Main, u86)
    0x1414ea920: (
        'se64_mf_ring16k_push64',
        (
            (0x1414ea920, 194, '55a547382a8b5a96a7d60877372dda6a376a849a5ceceea89bf1088bc6756416'),
        ),
    ),
    0x1414ea9f0: (
        'se64_mf_ring16k_pop64',
        (
            (0x1414ea9f0, 188, '968066386adefa98b8194299a4ce71864fc41c8fe155b8b472fb4b553a877739'),
        ),
    ),
    # Wave 62 (mn60): K94 BSShadowCullingProcess::Append (1.69% M, u58) & K95 RegisterShadowMapPass (0.44% M, u86)
    0x140e31f40: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_shadow_cull_append64(C,_mf,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e31f40, 145, 'b313071919451574f0d411b221fe6d1d0993b1e2bd46a2b771db0d52f1f7f2fd'),
        ),
    ),
    0x1414b3cc0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_accum_reg_shadow64(C,_mf,nt_1414b0df0,nt_1414f6100,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414b3cc0, 116, 'ba4389e7cb37450562fd1bfa5d15eee4907617a40455c48b4256c447793d26dc'),
        ),
    ),
    # Wave 63 (mn61): K96 BSShaderProperty::AddRenderPass pure leaf (0x14147c970, u85; inlines K89 AllocPass + 0x1414e9f10)
    0x14147c970: (
        'se64_mf_shprop_add_rpass64',
        (
            (0x14147c970, 264, 'b76033651c3dc9926e5a8c064f8cf3c55cdf21ea275b64b51ae7c41e8a7a5503'),
            (0x1414e9f10, 5,   'da6c72d1f9bafde8fe91dcadc604607478d1868634726305c7bac0878e83a5bd'),
        ),
    ),
    # Wave 64 (mn62): K97 BSCullingProcess::AppendToAccumulator (0x140e2a510, 553B, u58)
    0x140e2a510: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_cull_append_to_accum64(C,_mf,nt_140e2a740,nt_1414b31e0,nt_141504a60,se64_nt_import64(132u),se64_nt_import64(136u),nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e2a510, 553, 'aafb974925d91670e7f8efcb2bc01b853a2cbbf0b9b4630a4019420d55474f3c'),
            (0x1414ea480, 43,  '57f892fbd1d6da47108ae37cac09af90116743ea7a9244018a146596bf6331a8'),
        ),
    ),
    # Wave 65 (mn63): K98 BSGeometry light assign (0x1414a4060, u85), K99 RPassList::Clear (0x14147c880, u85), K100 BSFadeNode::OnVisible (0x14147aff0, u85)
    0x1414a4060: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_geom_assign_lights64(C,_mf,nt_14150aae0,nt_14150a7d0,nt_1414fdf10,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414a4060, 542, '59809639da796b078a345503fcc997b63b410faee786d44906eb101903c00443'),
            (0x1414fdf00, 8,   'ce6f7d0bc1641be579596b625873396d66b785cb9fa706329b3da74d74655a69'),
        ),
    ),
    0x14147c880: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_rpass_list_clear64(C,_mf,nt_1414ea410)',
        },
        (
            (0x14147c880, 57,  '137a6ba2913205f27facefa69f544fc98bc6167f8eea7f2bbc6a38662dca68de'),
            (0x1414ea410, 104, 'aac0365fd2a018f80db0d0aacedf6f11c4ec81741fb6907f5c83c5ebf0ad2fd8'),
        ),
    ),
    0x14147aff0: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_bsfade_onvis64(C,_mf,nt_14147b200,nt_140d1fce0)',
        },
        (
            (0x14147aff0, 512, '9b72c4016437ca6b306975b7f49a751a808f7e6245cef02bcde8544812a693b2'),
        ),
    ),
    # Wave 77 (mn73): K101 0x140e46200 Present pacer (bypass double-limiter when SE64_PRESENT_FPS_CAP<=60)
    # and K102 0x1414f2a40 BSBatchRenderer::GeometryGroup::Render (MultiBatch!)
    0x140e46200: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_present_pacer64(C,_mf,nt_141529180,nt_140ccbd00,nt_141529130,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x140e46200, 214, '742c6e9e98c0fff0419b9f45b939718a3000e504219e44f6d5899a42cefbceae'),
        ),
    ),
    0x1414f2a40: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_geom_group_render_fused64(C,_mf,nt_1414f4e30,nt_1401947e0,se64_nt_import64(132u),nt_1414f6d60,nt_1414f3b40,nt_1414dd380,nt_1414de0b0,nt_1414df440,nt_1414fbad0,nt_1414fbeb0,nt_1414fd460,nt_1414edf60,nt_140e4d070,nt_140e1b440,nt_1414e06c0,nt_1414e1130,nt_1414fcb20,nt_1414fcda0,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414f2a40, 603, '416b948e2ae53cf0793f502ca84f9bf31a669bea8a0770a0e5140c2c7171fc54'),
        ),
    ),
    # Wave 78 (mn74): K103 0x1414cfa40 (302B, u86, 0.93% Main) recursive translation/bound shift walk
    0x1414cfa40: (
        {
            'mode': 'full_wrap_expr',
            'call': 'se64_mf_shift_node_tree64(C,_mf,nt_lookup_fast64,se64_mf_nt_bridge_call64)',
        },
        (
            (0x1414cfa40, 302, '5303578c97f9cddce94561bf895d97514406ffa000b1c0dee0ddc870a2d7cb9b'),
        ),
    ),
}


def verify_mnfixes_image(image_name, reader):
    """Fail-closed SHA-256 verification of the --mnfixes pins of one extra image.
    Returns {impl: kernel}; an image without specs returns {}. Raises ValueError on any mismatch."""
    verified = {}
    specs = MNFIX_MAIN_SPECS if image_name is None else MNFIX_REDIST_SPECS.get(image_name, {})
    for target, (kernel, ranges) in sorted(specs.items()):
        for va, length, want_sha in ranges:
            blob = reader(va, length)
            if len(blob) != length:
                raise ValueError(f'mnfixes pin read short at 0x{va:x}: got {len(blob)}, want {length}')
            got_sha = hashlib.sha256(blob).hexdigest()
            if got_sha != want_sha:
                raise ValueError(f'mnfixes pin SHA-256 mismatch at 0x{va:x} (target 0x{target:x}): '
                                 f'got {got_sha}, want {want_sha}')
        verified[target] = kernel
    return verified


def wrap_mnfixes_body(target, text, kernel):
    """Wrap `int nt_<target>(SeCpu *C){...}` with the live-gated nt_mnfix64.h kernel + verbatim _orig,
    or inject a mid-function label_skip / multi_label_skip fast-path when kernel is a spec dict."""
    if isinstance(kernel, dict):
        mode = kernel.get('mode')
        if mode == 'full_wrap_expr':
            fn = nt_name(target)
            sig = f'int {fn}(SeCpu *C){{'
            if sig not in text:
                raise ValueError(f'mnfixes wrapper anchor missing for 0x{target:x}: {sig}')
            inner = f'{fn}_mforig' if f'static int {fn}_orig(' in text else f'{fn}_orig'
            wrapped = text.replace(sig, f'static __attribute__((noinline, cold)) int {inner}(SeCpu *C){{', 1)
            call_expr = kernel['call'].replace(f'{fn}_orig', inner)
            wrapped += (f'\nint {fn}(SeCpu *C){{'
                        f'int _mf=se64_mnfix_mode_c64(C);'
                        f'if(__builtin_expect(_mf!=0,0)){{'
                        f'int _mf_rc={call_expr};'
                        f'if(__builtin_expect(_mf_rc>=0,1))return _mf_rc;'
                        f'}}return {inner}(C);}}')
            return wrapped
        if mode == 'label_skip':
            sites = (kernel,)
        elif mode == 'multi_label_skip':
            sites = kernel['sites']
        else:
            raise ValueError(f'mnfixes unknown mode for 0x{target:x}: {mode!r}')
        out = text
        for site in sites:
            lbl = f'L_{site["label_pc"]:x}:;'
            skip = f'L_{site["skip_pc"]:x}:;'
            if out.count(lbl) != 1 or out.count(skip) != 1:
                raise ValueError(f'mnfixes label_skip anchor missing for 0x{target:x}: {lbl} / {skip}')
            out = out.replace(lbl, lbl + '\n' + site['inject'], 1)
        return out
    fn = nt_name(target)
    sig = f'int {fn}(SeCpu *C){{'
    if sig not in text:
        raise ValueError(f'mnfixes wrapper anchor missing for 0x{target:x}: {sig}')
    inner = f'{fn}_mforig' if f'static int {fn}_orig(' in text else f'{fn}_orig'
    wrapped = text.replace(sig, f'static __attribute__((noinline, cold)) int {inner}(SeCpu *C){{', 1)
    wrapped += (f'\nint {fn}(SeCpu *C){{'
                f'int _mf=se64_mnfix_mode_c64(C);'
                f'if(__builtin_expect(_mf!=0,0)){{'
                f'int _mf_rc={kernel}(C,_mf);'
                f'if(__builtin_expect(_mf_rc>=0,1))return _mf_rc;'
                f'}}return {inner}(C);}}')
    return wrapped


def verify_engfixes_image(reader):
    """Fail-closed SHA-256 verification of every pinned --engfixes target + helper range.
    `reader(va, n) -> bytes` reads from the target PE image. Raises ValueError on any mismatch."""
    verified = {}
    all_specs = dict(ENGFIXES_SPECS)
    all_specs.update(LZ4ZLIB_SPECS)
    for target, (kernel, ranges) in sorted(all_specs.items()):
        for va, length, want_sha in ranges:
            blob = reader(va, length)
            if len(blob) != length:
                raise ValueError(f'engfixes pin read short at 0x{va:x}: got {len(blob)}, want {length}')
            got_sha = hashlib.sha256(blob).hexdigest()
            if got_sha != want_sha:
                raise ValueError(f'engfixes pin SHA-256 mismatch at 0x{va:x} (target 0x{target:x}): '
                                 f'got {got_sha}, want {want_sha}')
        verified[target] = kernel
    return verified


def wrap_engfixes_body(target, text, kernel):
    """Wrap emitted `int nt_<target>(SeCpu *C){...}` with opt-in native kernel + verbatim _orig fallback."""
    fn = nt_name(target)
    sig = f'int {fn}(SeCpu *C){{'
    if sig not in text:
        raise ValueError(f'engfixes wrapper anchor missing for 0x{target:x}: {sig}')
    wrapped = text.replace(sig, f'static int {fn}_orig(SeCpu *C){{', 1)
    wrapped += (f'\nint {fn}(SeCpu *C){{'
                f'if(__builtin_expect(se64_engfixes_on64(),0)){{'
                f'int _ef_rc={kernel}(C);'
                f'if(__builtin_expect(_ef_rc>=0,1))return _ef_rc;'
                f'}}return {fn}_orig(C);}}')
    return wrapped


G = {}


# ----------------------------------------------------------------------------------------------
# Opt-in fail-closed SSE Engine Fixes stability & gameplay-bug ports (--ctdfixes, default OFF).
# Every site is pinned by exact GOG 1.6.1179.0 SHA-256 digest (zero private PE bytes in git).
# ----------------------------------------------------------------------------------------------
CTDFIXES_SPECS = {
    # Fix 1B: SaveGameMaxSize write cap (Win32FileType::Write, AE ID 109378; reserve cap at
    # 0x141530ffa is also pinned here AND verified driver-side in se64_ctdfixes64.h).
    0x141532080: {
        'name': 'SaveGameMaxSize',
        'mode': 'label_before_goto',
        'label_pc': 0x141532096,
        'next_pc': 0x14153209b,
        'inject': 'if(__builtin_expect(se64_ctdfixes_save_size_on64(),0)){L.r[7]=UINT64_C(0x8000000);C->r[7]=UINT64_C(0x8000000);}',
        'pins': (
            (0x141530ffa, 23, '1057088700fd23c2989627532118aa0a53846ebf6dc2825d61e518907c67740d'),
            (0x141532080, 201, '8f80bdbec84180c8cb94ec7a8cb496bc7d92c010ff1a811c8f822ae0e44000a5'),
        ),
    },
    # Fix 2: DoublePerkApply (ActorProcess::AddPerkEntry, AE ID 40022).
    0x140717810: {
        'name': 'DoublePerkApply',
        'mode': 'pre_wrap',
        'kernel': 'se64_ctdfix_add_perk_entry_dedup64',
        'pins': (
            (0x140717810, 415, 'fa6ab27e665e1ffb8f474f1fc131f33fd4465c0eca17d7537c7b6febb8ce959f'),
        ),
    },
    # Fix 3: CellInit (TESObjectCELL::GetLocation, AE ID 18905 + all resolved FormID helpers).
    0x1402b5340: {
        'name': 'CellInit',
        'mode': 'post_wrap_cell',
        'kernel': 'se64_ctdfix_cell_get_location_post64',
        'pins': (
            (0x1402b5340, 320, '723cc3a6316b946dd365f5374c8dbdb0889a22257b0b45d0859979726d0b2ae7'),
            (0x1401e0250, 41, 'ab1755ed467c83816d01d117dd6e9a38a3cdbad0abd756abfa067f1c5751d2f6'),
            (0x1401e1470, 75, '99df51f94d0fcecacb3362f9c24defc6ef4bec7d4b6187bf30cce1f9c9a61daf'),
            (0x1401c6400, 39, 'afbe0bcdcd9b4b6497912f568bbc99b00b87751ef4ec574c0be3fc53b960f54f'),
            (0x1401c8ba0, 66, 'b45965a0db61d3b2b97e6052536bcbe15d3b2f7914bade223b44c04668c637f9'),
            (0x1401dffd0, 158, 'b05dfbb6fd0c04b86e39c58ec7ded07d284b867af824c4ddad949e206377b7f3'),
            (0x140cc9ea0, 110, '0377cebed50d9c2c4538790cf4fb4f378a57a3f4687fa5686ab727e186b2f1aa'),
            (0x140ccab80, 112, '5d1d40e086ec12d729f4f2d7ce58ee01690cc7a9015a93adadd896f79b40dbca'),
            (0x140ccae40, 5, '95cd34517f0adc8f15b6acbafe7003341718f9b68707cf93365922bbd73c055b'),
            (0x1419a3920, 1024, '12f3e0576d447eb37b36d82ba0c1c5481b8f0d12fdc70347ce4a076b229d4c86'),
        ),
    },
    # Fix 4: AnimationLoadSignedCrash (BShkbAnimationGraph::GetAnimationFile).
    0x140bb56e0: {
        'name': 'AnimationLoadSignedCrash',
        'mode': 'pre_wrap',
        'kernel': 'se64_ctdfix_anim_get_file64',
        'pins': (
            (0x140bb56e0, 34, '5e7e30f64c8ee8fafd9753cf287bdace1a84bc98d239df3611659ab5ff1fe226'),
        ),
    },
    # Fix 5: VerticalLookSensitivity (PlayerControls::LookUpdate, root 0x14079dd60 + merged
    # chained unwind fragment 0x14079e19c..0x14079e25f containing mouse look block 0x14079e1ad).
    0x14079dd60: {
        'name': 'VerticalLookSensitivity',
        'mode': 'label_before_goto',
        'label_pc': 0x14079e1ef,
        'next_pc': 0x14079e1f7,
        'inject': 'if(__builtin_expect(se64_ctdfixes_all_on64(),0))se64_ctdfix_vlook_scale_cpu64(C,L.xmm[0]);',
        'pins': (
            (0x14079e1ad, 84, '78fa6b44e4414ad0e3433ee14522c77561e2afefc2fee7710386d376885fa2fe'),
        ),
    },
    # Fix 6: WaterflowAnimation (GetShaderTimer, AE ID 36650).
    0x14064ed70: {
        'name': 'WaterflowAnimation',
        'mode': 'pre_wrap',
        'kernel': 'se64_ctdfix_waterflow_timer64',
        'pins': (
            (0x14064ed70, 157, 'be31121b4cdd46007cd6927185cda30581615e7b031b3fd22d028f417cc2920c'),
        ),
    },
}


def verify_ctdfixes_image(reader):
    """Fail-closed SHA-256 verification of all 16 pinned GOG 1.6.1179.0 byte ranges.
    reader(va, n) -> bytes (or shorter/None on unmapped). Raises ValueError on any mismatch."""
    import hashlib
    checked = 0
    for target, spec in sorted(CTDFIXES_SPECS.items()):
        for va, n, want in spec['pins']:
            raw = reader(va, n)
            if not isinstance(raw, (bytes, bytearray)) or len(raw) != n:
                raise ValueError(
                    f'--ctdfixes {spec["name"]} ({target:#x}): short/unmapped read at {va:#x}+{n} '
                    f'(got {0 if raw is None else len(raw)}B)')
            got = hashlib.sha256(raw).hexdigest()
            if got != want:
                raise ValueError(
                    f'--ctdfixes {spec["name"]} ({target:#x}): SHA-256 mismatch at {va:#x}+{n}: '
                    f'got {got}, want {want}')
            checked += 1
    return checked


def patch_ctdfixes_body(target, text):
    """Apply fail-closed --ctdfixes wrapper/hook to one emitted NT function body."""
    spec = CTDFIXES_SPECS[target]
    fn = nt_name(target)
    mode = spec['mode']
    if mode == 'pre_wrap':
        sig = f'NT_FN int {fn}(SeCpu *C){{'
        if text.count(sig) != 1:
            raise ValueError(f'--ctdfixes {spec["name"]}: expected 1 {sig!r}, found {text.count(sig)}')
        orig = text.replace(sig, f'static int {fn}_orig(SeCpu *C){{', 1)
        wrap = (
            f'\nNT_FN int {fn}(SeCpu *C){{'
            f'if(__builtin_expect(se64_ctdfixes_all_on64(),0)){{'
            f'int _cf_rc={spec["kernel"]}(C);'
            f'if(__builtin_expect(_cf_rc>=0,1))return _cf_rc;'
            f'}}return {fn}_orig(C);}}'
        )
        return orig + wrap
    if mode == 'post_wrap_cell':
        sig = f'NT_FN int {fn}(SeCpu *C){{'
        if text.count(sig) != 1:
            raise ValueError(f'--ctdfixes {spec["name"]}: expected 1 {sig!r}, found {text.count(sig)}')
        orig = text.replace(sig, f'static int {fn}_orig(SeCpu *C){{', 1)
        wrap = (
            f'\nNT_FN int {fn}(SeCpu *C){{'
            f'uint64_t _cf_cell=C->r[1];'
            f'int _cf_rc={fn}_orig(C);'
            f'if(_cf_rc==0&&__builtin_expect(se64_ctdfixes_all_on64(),0))'
            f'{spec["kernel"]}(C,_cf_cell);'
            f'return _cf_rc;}}'
        )
        return orig + wrap
    if mode == 'label_before_goto':
        lbl = f'L_{spec["label_pc"]:x}:;'
        nxt_goto = f'goto L_{spec["next_pc"]:x};'
        if text.count(lbl) != 1:
            raise ValueError(f'--ctdfixes {spec["name"]}: expected 1 {lbl!r}, found {text.count(lbl)}')
        pos = text.index(lbl)
        after = pos + len(lbl)
        gpos = text.find(nxt_goto, after)
        if gpos < 0:
            raise ValueError(f'--ctdfixes {spec["name"]}: missing {nxt_goto!r} after {lbl!r}')
        # Fail-closed: ensure no intervening instruction label between label_pc and its fallthrough goto.
        between = text[after:gpos]
        if re.search(r'\nL_[0-9a-f]+:;', between):
            raise ValueError(f'--ctdfixes {spec["name"]}: intervening label between {lbl!r} and {nxt_goto!r}')
        return text[:gpos] + spec['inject'] + '\n' + text[gpos:]
    raise ValueError(f'--ctdfixes unknown mode {mode!r}')


def fragment_map(image):
    """{root_begin_va: [(frag_lo, frag_hi), ...]} of chained unwind fragments.

    A chained fragment is a RUNTIME_FUNCTION whose UNWIND_INFO has UNW_FLAG_CHAININFO:
    its code belongs to a parent function (hot/cold split) and runs in the parent's
    frame.  The chaininfo slot after the unwind codes (4-aligned) holds an INLINE
    parent RUNTIME_FUNCTION {BeginAddress,EndAddress,UnwindData} (RVAs); chains nest
    (frag -> frag -> root).  Every fragment range is walked to its chain ROOT and
    attached there, so the NT function of the root covers parent + all fragments.
    Verified on the pinned image: all 27,991 chains resolve (depth 1..7), no range
    overlaps, no fragment below its root."""
    import struct
    pe, base = image.pe, image.base
    entries = [(e.struct.BeginAddress, e.struct.EndAddress, e.struct.UnwindData)
               for e in pe.DIRECTORY_ENTRY_EXCEPTION]
    parent_of = {}
    for b, e, u in entries:
        parent_of[(b, e, u)] = None
        hdr = pe.get_data(u, 4)
        if (hdr[0] >> 3) & 4:  # UNW_FLAG_CHAININFO
            off = 4 + 2 * ((hdr[2] + 1) & ~1)
            parent_of[(b, e, u)] = struct.unpack_from('<III', pe.get_data(u + off, 12))
    frag_of_root = {}
    for (b, e, u), parent in parent_of.items():
        cur, seen = parent, 0
        while cur is not None:
            seen += 1
            if seen > 8 or cur not in parent_of:
                cur = None
                break
            if parent_of[cur] is None:
                break
            cur = parent_of[cur]
        if cur is None:
            continue
        frag_of_root.setdefault(cur[0], []).append((base + b, base + e))
    return {base + k: sorted(v) for k, v in frag_of_root.items()}


def _init(image_path, jumps_path, image=None):
    from pe64 import Image
    im = image if image is not None else Image(image_path)
    G['image'] = im
    ends = {a: b for a, b, _ in im.unwind_ranges()}
    G['ends'], G['starts'] = ends, sorted(ends)
    G['jumps'] = {}
    sp = G.get('switch_proofs_path')
    if sp:
        root = {}
        for pr in json.loads(Path(sp).read_text()).get('proven_switches', []):
            r = int(pr.get('chain_root') or pr['fragment'], 16)
            root.setdefault(r, {})[int(pr['site'], 16)] = [int(x, 16) for x in pr['targets']]
        G['switch_root'] = root
    if jumps_path:
        data = json.loads(Path(jumps_path).read_text())
        G['jumps'] = {int(a, 16): {int(pc, 16): [int(x, 16) for x in ts] for pc, ts in js.items()}
                      for a, js in data.get('functions', {}).items()}


def _analyse_one(target):
    """Returns (target, ok, reason, instructions[, leaf call targets][, abi2 summary]
    [, merged_mode]).  merged_mode (only while G['merge'] is set): 1 = built from
    parent+fragments (with --switch-relax: the relax-widened shape), 2 = merged with the
    strict (OFF) shape after the widened body proved ineligible, 0 = eligibility fallback
    to the unmerged shape (a merged function never loses the NT eligibility it has today),
    None = not a fragment root."""
    merge = G.get('merge')
    extra = merge.get(target) if merge else None
    try:
        fn = build_function(G['image'], target, G['ends'], G['starts'], G['jumps'], merge)
    except Exception as e:  # lift failure: Tier-0 keeps it (or it does not exist there either)
        return _analyse_result(target, None, 'lift: ' + re.sub(r'0x[0-9a-f]+', 'X', str(e))[:60], 0,
                               None, None, None, 1 if extra else None)
    cap = G['max'] + (sum(hi - lo for lo, hi in extra) if extra else 0)
    try:
        order, live_in = analyse(fn, cap, G.get('iat'), G.get('import_stubs'))
        emit(fn, order, live_in, set())
    except Ineligible as e:
        if not extra:
            return _analyse_result(target, None, str(e), len(fn.instructions), None, None, None, None)
        # --switch-relax widening: the newly decoded hot region can make the MERGED body
        # ineligible (e.g. flags live after one of its calls) while today's merged shape was
        # fine. Retry the merged shape WITHOUT the relaxed sites FIRST (the exact OFF decode);
        # only if that also fails, the unmerged fallback below runs (mode 0 as before).
        if G.get('switch_relax') or G.get('switch_lea_base'):
            saved = G['switch_relax']
            saved_lb = G['switch_lea_base']
            try:
                G['switch_relax'] = False
                G['switch_lea_base'] = False
                fnr = build_function(G['image'], target, G['ends'], G['starts'], G['jumps'], merge)
                order, live_in = analyse(fnr, cap, G.get('iat'), G.get('import_stubs'))
                emit(fnr, order, live_in, set())
                return _analyse_result(target, True, '', len(fnr.instructions), fnr, order, live_in, 2)
            except Exception:
                pass
            finally:
                G['switch_relax'] = saved
                G['switch_lea_base'] = saved_lb
        # A merged function must never lose NT eligibility it has today: retry the exact
        # unmerged shape (window decode) and record the fallback mode 0.
        try:
            fn2 = build_function(G['image'], target, G['ends'], G['starts'], G['jumps'])
            order, live_in = analyse(fn2, G['max'], G.get('iat'), G.get('import_stubs'))
            emit(fn2, order, live_in, set())
        except Ineligible:
            return _analyse_result(target, None, str(e), len(fn.instructions), fn, None, None, 1)
        except Exception as e2:
            return _analyse_result(target, None, 'error: ' + type(e2).__name__ + ' ' + str(e2)[:60],
                                   len(fn2.instructions), fn2, None, None, 1)
        return _analyse_result(target, True, '', len(fn2.instructions), fn2, order, live_in, 0)
    except Exception as e:
        return _analyse_result(target, None, 'error: ' + type(e).__name__ + ' ' + str(e)[:60],
                               len(fn.instructions), fn, None, None, 1 if extra else None)
    return _analyse_result(target, True, '', len(fn.instructions), fn, order, live_in,
                           1 if extra else None)


def _analyse_result(target, ok, reason, n, fn, order, live_in, mode):
    """Assemble the _analyse_one result tuple with FIXED positions:
    (target, ok, reason, instructions, leaf_call_targets, abi2_summary, merged_mode).
    leaf_call_targets is a set (empty unless --leaf-targets and eligible), abi2_summary a
    dict (None unless --abi-v2 and eligible; a merged root is ONE callee - the summary
    covers the merged body), merged_mode 1/0 only while --merge-fragments is on (else
    None).  Consumers index the fixed positions, never the tuple length."""
    res = [target, ok, reason, n, None, None, None, None]
    if G.get('leaf_targets'):
        # --leaf-targets: direct call / tail targets of this function (filtered by the
        # caller); a merged body contributes its fragment call/tail sites too (leaf
        # discovery composes with --merge-fragments).
        found = set()
        if ok and order is not None:
            for I in (order.values() if isinstance(order, dict) else order):
                k = getattr(I, 'kind', None)
                t = getattr(I, 'target', None)
                if k in ('call', 'tail', 'jcc_tail') and isinstance(t, int) and getattr(I, 'imp', None) is None:
                    found.add(t)
        res[4] = found
    if G.get('abi2_collect'):
        # --abi-v2: callee summary of this function for the interprocedural preservation
        # proof (collected for every eligible function - leaves and data seeds included).
        if ok and fn is not None:
            try:
                summ = _abi2_summarise(fn, order, live_in)
            except Exception:  # a failed summary only loses the optimisation, never eligibility
                summ = {'pre_local': frozenset(), 'edges': set(), 'tails': set(), 'wild': True}
            res[5] = summ
    if G.get('merge') is not None:
        res[6] = mode
    if G.get('inline_budget') and ok and order is not None and fn is not None and mode is None:
        # --inline-leaves: inline summary (never for fragment roots: their emitted shape
        # depends on the merge mode; a leaf is a plain single-range function)
        try:
            res[7] = inline_leaf_summary(fn, order, live_in, G['inline_budget'])
        except Exception:
            res[7] = None
    return tuple(res)


_INL_CACHE = {}


def _inline_bodies(order):
    """(fn, order) of every inlined callee of an analysed caller (per-process cache). The
    callee is rebuilt exactly like _emit_one rebuilds an unmerged function, so the inlined
    body is the very body its out-of-line NT copy has; its summary must match the one the
    caller was analysed with (else the caller's liveness would be wrong: hard error)."""
    out = {}
    for I in order:
        if I.kind != 'inl' or I.target in out:
            continue
        hit = _INL_CACHE.get(I.target)
        if hit is None:
            cfn = build_function(G['image'], I.target, G['ends'], G['starts'], G['jumps'])
            corder, clive = analyse(cfn, G['max'], G.get('iat'), G.get('import_stubs'))
            summ = inline_leaf_summary(cfn, corder, clive, G['inline_budget'])
            if summ != G['inl'][I.target]:
                raise SystemExit('native_tier64: --inline-leaves summary drift for %x' % I.target)
            hit = (cfn, corder)
            _INL_CACHE[I.target] = hit
        out[I.target] = hit
    return out


def _emit_one(target):
    merge = G.get('merge')
    extra = merge.get(target) if merge else None
    mode = G.get('merged_mode', {}).get(target, 1)
    if extra and mode:
        # merged shape that passed the analysis trial (mode 1 = relax-widened, mode 2 = the
        # strict merged shape after the relax widening proved ineligible); the scaled analyse
        # cap matches _analyse_one or the eligibility trial would not be representative.
        saved = G.get('switch_relax')
        try:
            if mode == 2:
                G['switch_relax'] = False   # rebuild exactly the shape the trial proved
            fn = build_function(G['image'], target, G['ends'], G['starts'], G['jumps'], merge)
        finally:
            if mode == 2 and saved is not None:
                G['switch_relax'] = saved
        cap = G['max'] + sum(hi - lo for lo, hi in extra)
    else:
        # unmerged shape (not a fragment root, or the mode-0 eligibility fallback recorded
        # by the analysis phase - coverage never regresses, the emitted shape is the one
        # that was proven eligible).
        fn = build_function(G['image'], target, G['ends'], G['starts'], G['jumps'])
        cap = G['max']
    order, live_in = (analyse(fn, cap, G.get('iat'), G.get('import_stubs'), G.get('abi2'), True, G.get('inl'))
                      if G.get('abi2_pub') else
                      analyse(fn, cap, G.get('iat'), G.get('import_stubs'), G.get('abi2'), False, G.get('inl')))
    try:
        text, callees = emit(fn, order, live_in, G['nt_set'],
                             _inline_bodies(order) if G.get('inl') else None)
    except Ineligible as e:
        return target, None, str(e), set(), '', (0, 0)
    import lift as _lift
    extras = sorted(h for h, markers in _lift.EXTENSION_HEADERS.items() if any(m in text for m in markers))
    v2 = [I.extras[4] for I in order if I.extras[4]]
    st = (len(v2), sum(len(R) for R in v2))
    if G.get('inl'):
        st = st + (sum(1 for I in order if I.kind == 'inl'),)
    return target, text, '', callees, ','.join(extras), st


# -------------------------------------------------------------------------------------------
# Multi-image mode (--extra-image TAG:PATH[:BASE]): NT units + a per-image table for a pinned
# redistributable guest image (tools/se64/redist64.py), executed by the driver as lifted guest
# code (child_redist_jump) and now also as NT code (nt_driver64.h consults the exported
# descriptor se_nt_extra_images64 after the main-image range misses).
# -------------------------------------------------------------------------------------------
IMPORT_BASE = 0x7001000000  # nt_import_table64.h: canonical index i <-> thunk 0x7001000000+16*i


def _extra_image_spec(item):
    """Parse TAG:PATH[:BASE], match the file against the redist64.py pins (sha256) and return
    (tag, spec, Image of the ORIGINAL file-layout DLL). BASE, when given, must equal the pinned
    guest load address (= the PE ImageBase of the pin; a rebased redist image would need its
    relocation law applied first and is refused instead of silently lifted wrong)."""
    import copy
    from pe64 import Image
    from redist64 import REDIST
    parts = item.split(':')
    if len(parts) not in (2, 3):
        raise SystemExit('native_tier64: --extra-image expects TAG:PATH[:BASE], got %r' % item)
    tag, path = parts[0], parts[1]
    if not re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*', tag):
        raise SystemExit('native_tier64: extra-image TAG must be a C identifier fragment, got %r' % tag)
    _reject_flat_memory_image(path)
    im = Image(path)
    spec = next((s for s in REDIST if im.sha256 == s['sha256']), None)
    if spec is None:
        raise SystemExit('native_tier64: %s is not a pinned redistributable image (redist64.py sha256 pins)' % path)
    if spec['image_base'] != im.base:
        raise SystemExit('native_tier64: %s: PE ImageBase %#x != pinned guest base %#x' % (path, im.base, spec['image_base']))
    if len(parts) == 3 and int(parts[2], 16) != spec['image_base']:
        raise SystemExit('native_tier64: %s: BASE %#s != pinned guest base %#x' % (path, parts[2], spec['image_base']))
    return tag, spec, im


def _extra_bound_view(spec, im):
    """The exact guest-visible bytes child_redist_jump maps (redist64.mapped_image: SizeOfImage
    with every IAT slot loader-bound), as a pe64.Image view. Headers, .pdata, imports and the
    section table come from the original file (identical content); only self.data differs."""
    import copy
    from redist64 import mapped_image
    data, bindings = mapped_image(spec, im)
    if len(data) != spec['size_of_image']:
        raise SystemExit('native_tier64: %s: bound image is %d bytes, pin says %#x' % (spec['name'], len(data), spec['size_of_image']))
    view = copy.copy(im)
    view.data = data
    return view, bindings


def _extra_iat(bindings):
    """{IAT slot: (canonical main-table index, thunk)} for redist slots bound to a main-image
    import thunk (the loader law of nt_import_table64.h). Slots bound to an explicit stop
    address (redist64.REDIST_STOP_BASE) are NOT imports: their calls keep the runtime-value
    icall route and stop in the driver exactly as they do on Tier-0."""
    out = {}
    for b in bindings:
        t = int(b['target'], 16)
        off = t - IMPORT_BASE
        if off >= 0 and off % 16 == 0 and off // 16 < 65536:
            out[int(b['slot'], 16)] = (off // 16, t)
    return out


def _extra_init_state(an, args):
    """(Re)install the worker globals for one extra image: the composition policy of the
    newer main-image flags is applied HERE (see the comment block below)."""
    G['leaf_targets'] = False
    G['switch_proofs_path'] = None
    G.pop('switch_root', None)
    # --abi-v2 is CLEARED for extra images: the PRE map is keyed by main-image addresses
    # and was proven over the MAIN call graph; an extra-image address must never consult
    # it (a coincidentally equal address would skip reloads against an unrelated proof).
    # Extra-image bodies therefore keep the v1 protocol unconditionally.
    G.pop('abi2', None)
    G['abi2_collect'] = False
    # --merge-fragments is CLEARED for extra images: the fragment map is keyed by
    # MAIN-image chain-root addresses; an extra-image address must never consult it.
    G.pop('merge', None)
    G.pop('merged_mode', None)
    _init(None, None, image=an['view'])
    G['max'] = args.max_instructions
    G['iat'] = an['iat']
    G['import_stubs'] = import_stubs(an['view'], an['iat']) if an['iat'] else None
    G['vector_fp'] = bool(args.vector_fp)
    G['vfp_stats'] = Counter() if args.vector_fp else None
    G['vector_int'] = bool(getattr(args, 'vector_int', False))
    G['vint_stats'] = Counter() if getattr(args, 'vector_int', False) else None


def _analyse_extra_image(item, args, ctx):
    """Phase 1 for one --extra-image: pin check, IAT-bound view, target law (.pdata starts ∪
    pinned import-thunk impl roots, chained fragments excluded) and the parallel eligibility
    analysis. Pure state, no output files; _emit_extra_image writes the units/table."""
    tag, spec, im = _extra_image_spec(item)
    view, bindings = _extra_bound_view(spec, im)
    iat = _extra_iat(bindings) if args.direct_imports else None
    ends = {a: b for a, b, _ in view.unwind_ranges()}
    starts = sorted(ends)
    chained = set()
    for a, _b, unwind in view.unwind_ranges():
        try:
            flags = view.pe.get_data(unwind - view.base, 1)[0] >> 3
        except Exception:
            continue
        if flags & 4:
            chained.add(a)
    # Dispatch entry points of the pinned import thunks: several Intel-table routines carry no
    # unwind entry at all (MSVC omits unwind info for leaves); without them the driver would
    # keep routing those imports to Tier-0 forever (targets from .pdata alone miss them).
    impl_roots = sorted({impl for impl, _name in spec['thunks'].values()})
    targets = sorted((set(starts) | set(impl_roots)) - chained)
    # Extra images compose with the newer main-image flags through the shared worker globals:
    # - leaf_targets is RESET: it changes the _analyse_one return protocol (leaf discovery tuple)
    #   and the main-image target law; an extra image keeps its own law (.pdata ∪ pinned impl
    #   roots) - the pinned thunks already cover the leaf impls MSVC left without unwind info.
    # - switch_proofs is CLEARED: the proofs file is keyed by MAIN-image chain-root addresses
    #   (a main proof must never be attached to a coincidentally equal extra-image address).
    # - switch_heuristic / itail_fast are INHERITED: both are exactness-preserving by
    #   construction (a listed switch case is what the guest jmp does; the itail fast lookup
    #   only ever fires for main-table entries, an extra tail keeps the dispatch route).
    # - import_stubs is RECOMPUTED from the extra image: `call rel32` to a `jmp [rip+IAT]`
    #   trampoline inside redist code is the same direct-import site as on the main image
    #   (R21 par6 step 3), resolved through the same loader law (_extra_iat thunks).
    # Extra images compose with the newer main-image flags through the shared worker globals:
    # - leaf_targets is RESET: it changes the _analyse_one return protocol (leaf discovery tuple)
    #   and the main-image target law; an extra image keeps its own law (.pdata ∪ pinned impl
    #   roots) - the pinned thunks already cover the leaf impls MSVC left without unwind info.
    # - switch_proofs is CLEARED: the proofs file is keyed by MAIN-image chain-root addresses
    #   (a main proof must never be attached to a coincidentally equal extra-image address).
    # - switch_heuristic / itail_fast are INHERITED: both are exactness-preserving by
    #   construction (a listed switch case is what the guest jmp does; the itail fast lookup
    #   only ever fires for main-table entries, an extra tail keeps the dispatch route).
    # - import_stubs is RECOMPUTED from the extra image: `call rel32` to a `jmp [rip+IAT]`
    #   trampoline inside redist code is the same direct-import site as on the main image
    #   (R21 par6 step 3), resolved through the same loader law (_extra_iat thunks).
    G['leaf_targets'] = False
    G['switch_proofs_path'] = None
    G.pop('switch_root', None)
    G.pop('abi2', None)            # --abi-v2 is main-image only (see _extra_init_state)
    G['abi2_collect'] = False
    G.pop('merge', None)           # --merge-fragments is main-image only (chain-root keys)
    G.pop('merged_mode', None)
    _init(None, None, image=view)
    G['max'] = args.max_instructions
    G['iat'] = iat
    G['import_stubs'] = import_stubs(view, iat) if iat else None
    G['vector_fp'] = bool(args.vector_fp)
    G['vfp_stats'] = Counter() if args.vector_fp else None
    G['vector_int'] = bool(getattr(args, 'vector_int', False))
    G['vint_stats'] = Counter() if getattr(args, 'vector_int', False) else None
    reasons = Counter()
    eligible, sizes = [], {}
    with ctx.Pool(args.jobs) as pool:
        for res in pool.imap_unordered(_analyse_one, targets, chunksize=32):
            target, ok, reason, n = res[:4]
            if ok:
                eligible.append(target)
                sizes[target] = n
            else:
                reasons[reason.split(':')[0] if reason.startswith('lift') else reason] += 1
    eligible.sort()
    print('extra image %s (%s): analysed targets=%d eligible=%d' % (tag, spec['name'], len(targets), len(eligible)))
    for r, n in reasons.most_common(10):
        print(f'{n:7d}  {r}  [{tag}]')
    return {'tag': tag, 'spec': spec, 'view': view, 'iat': iat, 'eligible': eligible, 'sizes': sizes,
            'reasons': reasons, 'targets': len(targets), 'impl_roots': impl_roots,
            'chained_fragments_excluded': len(chained & set(starts))}


def _redist_subset_closure(ans, args, ctx):
    """--redist-subset keep-set per image: the pure import-target impl roots closed under
    direct NT callees. The walk emits each candidate once under ITS OWN image's worker state
    (the fork pools are not used - the closure is tiny: pure rows are proven leaves, so the
    keep set is the roots plus whatever they call inside the extra images). Emission binds
    direct calls against the UNION of all extra images' eligible sets, so a cross-image
    callee becomes a direct NT call and is pulled into its image's keep set (the closure
    property guarantees every bound callee of a kept body is itself kept -> the merged
    library links). Returns ({tag: sorted keep list}, {tag: n_closure_added})."""
    rows = G.get('redist_rows') or []
    ranges = [(min(a['eligible']), max(a['eligible']) + 1, a['tag']) for a in ans if a['eligible']]
    union = set().union(*[set(a['eligible']) for a in ans]) if ans else set()

    def owner(addr):
        for lo, hi, tag in ranges:
            if lo <= addr < hi:
                return tag
        return None

    keep = {a['tag']: set() for a in ans}
    texts, callees_all, extras_all = {a['tag']: {} for a in ans}, {a['tag']: {} for a in ans}, {a['tag']: {} for a in ans}
    by_tag = {a['tag']: a for a in ans}
    wl = sorted({(a['tag'], r['impl']) for a in ans for r in rows
                 if r['tag'] == a['tag'] and r['verdict'] in ('pure_reg', 'pure_const')
                 and r['impl'] in set(a['eligible'])})
    roots = {tag: sum(1 for t_, _t in wl if t_ == tag) for tag in keep}
    while wl:
        tag = wl[0][0]
        items = sorted({t for t_, t in wl if t_ == tag})
        wl = [(t_, t) for t_, t in wl if t_ != tag]
        a = by_tag[tag]
        _extra_init_state(a, args)
        G['nt_set'] = union
        for t in items:
            if t in keep[tag]:
                continue
            _tgt, text, reason, callees, extras, _st = _emit_one(t)
            if text is None:
                raise SystemExit('native_tier64: --redist-subset emission failed after a successful '
                                 'analysis for %s %#x: %s' % (a['spec']['name'], t, reason))
            keep[tag].add(t)
            texts[tag][t] = text
            callees_all[tag][t] = callees
            extras_all[tag][t] = extras
            for ct in callees:
                o = owner(ct)
                if o is not None and ct not in keep[o] and (o, ct) not in wl:
                    wl.append((o, ct))
        wl.sort()
    for a in ans:
        a['texts'], a['callees_all'], a['extras_all'] = texts[a['tag']], callees_all[a['tag']], extras_all[a['tag']]
    return keep, {tag: len(keep[tag]) - roots.get(tag, 0) for tag in keep}


def _emit_extra_image(an, args, out, ctx, keep=None):
    """Phase 2 for one --extra-image: emit the unit files + the per-image exact-entry table.
    keep=None emits every eligible function (the default full-image law); keep=<sorted list>
    (--redist-subset) emits only the closure - the per-image table then lists only those
    entries, so every other redist function keeps its unchanged dispatch route (Tier-0 under
    the turn) exactly as in a build without --extra-image."""
    tag, spec = an['tag'], an['spec']
    sizes = an['sizes']
    if keep is None:
        _extra_init_state(an, args)
        G['nt_set'] = set(an['eligible'])
        texts, extras_all, emit_fail, callees_all = {}, {}, Counter(), {}
        with ctx.Pool(args.jobs) as pool:
            for target, text, reason, callees, extras, _v2 in pool.imap_unordered(_emit_one, an['eligible'], chunksize=16):
                if text is None:
                    emit_fail[reason] += 1
                    continue
                texts[target] = text
                extras_all[target] = extras
                callees_all[target] = callees
        if emit_fail:
            raise SystemExit('native_tier64: extra image %s: emission failed after a successful trial: %r'
                             % (spec['name'], emit_fail.most_common(5)))
        final = sorted(texts)
    else:
        texts, callees_all, extras_all = an['texts'], an['callees_all'], an['extras_all']
        final = list(keep)
    mnfixes_wrapped = []
    if getattr(args, 'mnfixes', False):
        try:
            mf = verify_mnfixes_image(spec['name'], an['view'].read)
        except ValueError as e:
            raise SystemExit(f'native_tier64: {e}')
        for mf_t, kernel in sorted(mf.items()):
            if mf_t not in final:
                raise SystemExit(f'native_tier64: --mnfixes target 0x{mf_t:x} not emitted for {spec["name"]}')
            texts[mf_t] = wrap_mnfixes_body(mf_t, texts[mf_t], kernel)
            ext = [h for h in extras_all[mf_t].split(',') if h]
            if 'nt_mnfix64.h' not in ext:
                ext.append('nt_mnfix64.h')
            extras_all[mf_t] = ','.join(ext)
            mnfixes_wrapped.append(f'0x{mf_t:x}')
    units, cur, cur_n = [], [], 0
    for t in final:
        cur.append(t)
        cur_n += sizes.get(t, 1)
        if cur_n >= args.unit_instructions:
            units.append(cur)
            cur, cur_n = [], 0
    if cur:
        units.append(cur)
    names = []
    for k, members in enumerate(units):
        hdrs = sorted({h for t in members for h in extras_all[t].split(',') if h})
        body = ['#include "native_tier64.h"']
        if args.direct_imports:
            body.append('#include "nt_import_table64.h"')
        if G.get('redist'):
            body.append('#include "nt_redist64.h"')
        body += [f'#include "{h}"' for h in hdrs]
        decl = sorted(set().union(*[callees_all[m] for m in members]) - set(members)) if members else set()
        body.append('\n'.join(f'int {nt_name(t)}(SeCpu*);' for t in decl))
        body.append('\n'.join(f'int {nt_name(t)}(SeCpu*);' for t in members))
        body += [texts[t] for t in members]
        data = '\n'.join(body) + '\n'
        name = f'nt_unit_{tag}_{k:04d}.c'
        p = out / 'src' / name
        if not p.is_file() or p.read_text() != data:
            p.write_text(data)
        names.append(name)
    hid = '__attribute__((visibility("hidden")))'
    if not final:
        # --redist-subset with no pure row kept for this image: nothing to serve. The image is
        # skipped entirely (no units, no per-image table, no descriptor range) - an empty table
        # would be rejected by the driver's arming validation anyway.
        print('extra image %s (%s): subset kept 0 of %d eligible - image skipped'
              % (tag, spec['name'], len(an['eligible'])))
        rep = {'tag': tag, 'name': spec['name'], 'sha256': spec['sha256'], 'base': hex(spec['image_base']),
               'size': hex(spec['size_of_image']), 'targets': an['targets'], 'eligible': len(an['eligible']),
               'emitted': 0, 'units': 0, 'lo': hex(spec['image_base']), 'hi': hex(spec['image_base']),
               'emitted_list': [], 'skipped_empty_subset': True}
        return rep
    table = ['#include "native_tier64.h"', '#include "native_tier_table64.h"']
    if keep is not None:
        table.append(f'/* Extra NT image table (SUBSET): {spec["name"]} (redist64.py pin) at guest base '
                     f'{spec["image_base"]:#x}, generated by native_tier64.py --extra-image --redist-subset.')
        table.append(f' * Only the pure import targets and their NT callees ({len(final)} of '
                     f'{len(an["eligible"])} eligible) are entries; every other function of this image')
        table.append(' * is NOT an entry and keeps the unchanged dispatch route (Tier-0 under the turn). */')
    else:
        table.append(f'/* Extra NT image table: {spec["name"]} (redist64.py pin) at guest base '
                     f'{spec["image_base"]:#x}, generated by native_tier64.py --extra-image. */')
    table.append('\n'.join(f'int {nt_name(t)}(SeCpu*);' for t in final))
    table.append(f'{hid} const SeNtEntry64 se_nt_{tag}_entries64[]={{')
    table.append(',\n'.join(f'{{UINT64_C(0x{t:x}),{nt_name(t)}}}' for t in final))
    table.append('};')
    table.append(f'{hid} const unsigned se_nt_{tag}_count64={len(final)}u;')
    table.append(f'{hid} SeNtFn64 se64_nt_lookup_{tag}_64(uint64_t entry){{')
    table.append(f' unsigned lo=0,hi=se_nt_{tag}_count64;')
    table.append(' while(lo<hi){unsigned mid=(lo+hi)/2;uint64_t e=se_nt_%s_entries64[mid].entry;' % tag)
    table.append('  if(e==entry)return se_nt_%s_entries64[mid].fn;if(e<entry)lo=mid+1;else hi=mid;}' % tag)
    table.append(' return 0;')
    table.append('}')
    (out / 'src' / f'nt_table_{tag}.c').write_text('\n'.join(table) + '\n')
    rep = {'tag': tag, 'name': spec['name'], 'sha256': spec['sha256'], 'base': hex(spec['image_base']),
           'size': hex(spec['size_of_image']), 'targets': an['targets'],
           'impl_roots': [hex(t) for t in an['impl_roots']],
           'chained_fragments_excluded': an['chained_fragments_excluded'],
           'eligible': len(an['eligible']), 'emitted': len(final),
           'direct_import_calls': sum(t.count('se64_nt_import64(') for t in texts.values()),
           'iat_import_slots': len(an['iat']) if an['iat'] else 0,
           'instructions_emitted': sum(sizes[t] for t in final), 'units': len(names),
           'ineligible': an['reasons'].most_common(), 'emit_fail': [],
           'lo': hex(min(final)), 'hi': hex(max(final) + 1), 'emitted_list': sorted(final)}
    if mnfixes_wrapped:
        rep['mnfixes'] = mnfixes_wrapped
    if keep is not None:
        rep['subset'] = {'kept': len(final), 'full_eligible': len(an['eligible']),
                         'dropped': len(an['eligible']) - len(final)}
    print('extra image %s (%s): targets=%d eligible=%d emitted=%d units=%d lo=%s hi=%s'
          % (tag, spec['name'], rep['targets'], rep['eligible'], rep['emitted'], rep['units'], rep['lo'], rep['hi']))
    for r, n in an['reasons'].most_common(10):
        print(f'{n:7d}  {r}  [{tag}]')
    return rep




def _write_redist_nt(out, redist_purity, extra_reports, guard=False):
    """--redist-nt artifacts: nt_redist64.h (inline thunk -> pure NT impl resolver used by the
    main units' import/icall tier 0) and the image-mapping helper appended to nt_images.c.

    Rows only for impls that are pure (redist_purity64: pure_reg/pure_const) AND actually
    emitted into the per-image table (an ineligible lift drops the row; the call site then
    takes its unchanged chain: driver table tiers, se_call, turn). pure_const rows read
    read-only image constants at raw guest addresses, so they resolve only while the image
    is mapped (child_redist_jump maps it on the first dispatch route; se64_nt_redist_mapped64
    caches a regions-gate scan - decline keeps the turn-bound route)."""
    emitted = {}
    for r in extra_reports:
        emitted[r['tag']] = set(r.get('emitted_list') or ())
    rows = [r for r in redist_purity
            if r['verdict'] in ('pure_reg', 'pure_const') and r['impl'] in emitted.get(r['tag'], ())]
    images = []
    for r in extra_reports:
        base = int(r['base'], 16)
        idx = next((i for i, im in enumerate(images) if im[0] == base), None)
        if idx is None:
            idx = len(images)
            images.append((base, 0, r['tag']))
        images[idx] = (base, max(images[idx][1], int(r['size'], 16)), r['tag'])
    img_index = {b: i for i, (b, _s, _t) in enumerate(images)}
    hdr = ['#ifndef SE64_NT_REDIST64_H', '#define SE64_NT_REDIST64_H',
           '/* Generated by native_tier64.py --redist-nt: pure redist import rows.',
           ' * Purity proven per thunk by redist_purity64.py from the IAT-bound guest bytes:',
           ' * leaf (no calls at all), no writable image data / IAT / TLS access, memory operands',
           ' * only via caller-provided registers or the stack, plus rip-relative reads that',
           ' * resolve into READ-ONLY image sections (pure_const: the NT body reads those guest',
           ' * bytes raw, so the row resolves only while the image is mapped).',
           ' * The impure pinned entries (any call, e.g. X3DAudioCalculate) are NOT listed and',
           ' * keep the turn-bound dispatch route. A row whose impl was not emitted is dropped:',
           ' * the call site falls back to its unchanged chain. */',
           '#include "native_tier_table64.h"']
    for r in rows:
        hdr.append('int %s(SeCpu*); /* %s: %s */' % (nt_name(r['impl']), r['name'], r['verdict']))
    hdr.append('int se64_nt_redist_mapped64(SeCpu *c, unsigned image);')
    # --redist-guard (R21 ntcode1 census: every icall site that misses nt_lookup_fast64 -
    # D3D11 bridge virtuals, Tier-0 targets - paid an OUT-OF-LINE call to the switch below
    # (clang outlines it: 0.39 % of the O18 main thread as its own symbol, plus the caller-saved
    # spills around the call at the site). The rows' thunks span one small window [lo, hi]:
    # an inline unsigned range test returns 0 for every thunk outside it - exactly the
    # switch's default - and only in-window thunks reach the (noinline) switch. Default OFF
    # writes the header byte-identically.
    sw_name = 'se64_nt_redist_import64'
    if guard and rows:
        lo = min(r['thunk'] for r in rows)
        hi = max(r['thunk'] for r in rows)
        # a compile-time constant thunk (the direct-import sites) folds the inline switch to
        # the row's pointer (or 0) - no call at all; a runtime thunk (icall sites) takes the
        # range test and only in-window values call the outlined copy of the same switch.
        sw_name = 'se64_nt_redist_switch_inl64'
        hdr.append('static inline __attribute__((always_inline)) SeNtFn64 %s(SeCpu *c, uint64_t thunk);' % sw_name)
        hdr.append('__attribute__((noinline)) static SeNtFn64 se64_nt_redist_switch64(SeCpu *c, uint64_t thunk) '
                   '{ return %s(c, thunk); }' % sw_name)
        hdr.append('static inline __attribute__((always_inline)) SeNtFn64 se64_nt_redist_import64(SeCpu *c, uint64_t thunk) {')
        hdr.append('    if (__builtin_constant_p(thunk)) return %s(c, thunk);' % sw_name)
        hdr.append('    if (__builtin_expect(thunk - UINT64_C(%#x) > UINT64_C(%#x), 1)) return (SeNtFn64)0; '
                   '/* --redist-guard: outside [%#x,%#x] = the switch default */' % (lo, hi - lo, lo, hi))
        hdr.append('    return se64_nt_redist_switch64(c, thunk);')
        hdr.append('}')
        hdr.append('static inline __attribute__((always_inline)) SeNtFn64 %s(SeCpu *c, uint64_t thunk) {' % sw_name)
    else:
        hdr.append('static inline SeNtFn64 se64_nt_redist_import64(SeCpu *c, uint64_t thunk) {')
    hdr.append('    switch (thunk) {')
    for r in sorted(rows, key=lambda r: r['thunk']):
        if r['verdict'] == 'pure_reg':
            hdr.append('    case UINT64_C(%#x): return (SeNtFn64)%s; /* %s pure_reg */'
                       % (r['thunk'], nt_name(r['impl']), r['name']))
        else:
            k = img_index[r['base']]
            hdr.append('    case UINT64_C(%#x): return se64_nt_redist_mapped64(c,%du)?(SeNtFn64)%s:(SeNtFn64)0; '
                       '/* %s pure_const */' % (r['thunk'], k, nt_name(r['impl']), r['name']))
    hdr.append('    default: return (SeNtFn64)0;')
    hdr.append('    }')
    hdr.append('}')
    hdr.append('#define SE64_NT_REDIST_ROWS64 %du' % len(rows))
    hdr.append('#endif')
    (out / 'src' / 'nt_redist64.h').write_text('\n'.join(hdr) + '\n')
    if not images:
        return rows
    imgs = ['#include "heap64.h"', '#include "execution_state64.h"',
            'struct SeRedistMap64 { uint64_t base, size; int mapped; };',
            'static struct SeRedistMap64 se_redist_maps64[] = {']
    for base, size, _tag in images:
        imgs.append('    { UINT64_C(%#x), UINT64_C(%#x), 0 },' % (base, size))
    imgs.append('};')
    imgs.append('''/* 1 iff [base,base+size) is one mapped region of the caller cpu's guest space: the dispatch
 * route (child_redist_jump) maps each redist image read-only on first use, under the turn.
 * pure_const NT bodies read read-only image constants at raw guest addresses, so they may run
 * NT->NT only once the mapping exists; the scan runs under the regions read lock and its
 * result is cached (the mapping is process-lifetime). Decline keeps the turn-bound route. */
__attribute__((visibility("default"))) int se64_nt_redist_mapped64(SeCpu *c, unsigned image) {
    if (image >= (unsigned)(sizeof se_redist_maps64 / sizeof se_redist_maps64[0])) return 0;
    struct SeRedistMap64 *s = &se_redist_maps64[image];
    if (__atomic_load_n(&s->mapped, __ATOMIC_ACQUIRE)) return 1;
    if (!c) return 0;
    SeExecutionTurn *turn = (SeExecutionTurn *)c->execution_context;
    SeHeap *h = turn ? turn->space : NULL;
    if (!h) return 0;
    int ok = 0;
    pthread_rwlock_rdlock(&h->regions_gate);
    for (size_t i = 0; i < h->count; ++i) {
        const SeRegion *r = &h->regions[i];
        if (s->base >= r->base && s->base + s->size <= r->base + r->size) { ok = 1; break; }
    }
    pthread_rwlock_unlock(&h->regions_gate);
    if (ok) __atomic_store_n(&s->mapped, 1, __ATOMIC_RELEASE);
    return ok;
}''')
    with (out / 'src' / 'nt_images.c').open('a') as f:
        f.write('\n'.join(imgs) + '\n')
    return rows
def _write_extra_descriptor(out, reps):
    """nt_images.c: the optional multi-image descriptor the driver dlsym's (native_tier_table64.h
    SeNtImage64). Ranges are sorted by construction (reps are emitted in --extra-image order,
    validated non-overlapping here); the driver re-validates at arming and refuses drift."""
    hid = '__attribute__((visibility("hidden")))'
    body = ['#include "native_tier64.h"', '#include "native_tier_table64.h"',
            '/* Generated by native_tier64.py --extra-image: per-image NT tables for the pinned',
            ' * redistributable guest images. se_nt_extra_images64/count64 is the OPTIONAL dlsym',
            ' * surface the driver consults after the main-image range misses (nt_driver64.h);',
            ' * a library built without --extra-image does not define it and behaves exactly as',
            ' * before. Entries sorted by lo; ranges must not overlap each other nor the main',
            ' * table range (validated at generation time and again by the driver at arming). */']
    for r in reps:
        tag = r['tag']
        body.append(f'extern {hid} const SeNtEntry64 se_nt_{tag}_entries64[];')
        body.append(f'extern {hid} const unsigned se_nt_{tag}_count64;')
        body.append(f'extern {hid} SeNtFn64 se64_nt_lookup_{tag}_64(uint64_t);')
    spans = sorted((int(r['lo'], 16), int(r['hi'], 16), r['tag']) for r in reps)
    for (lo1, hi1, t1), (lo2, hi2, _t2) in zip(spans, spans[1:]):
        if hi1 > lo2:
            raise SystemExit('native_tier64: extra-image ranges overlap: %s ends %#x, %s starts %#x' % (t1, hi1, _t2, lo2))
    body.append('__attribute__((visibility("default"))) const SeNtImage64 se_nt_extra_images64[]={')
    body.append(',\n'.join(f'{{UINT64_C(0x{lo:x}),UINT64_C(0x{hi:x}),se64_nt_lookup_{tag}_64}}' for lo, hi, tag in spans))
    body.append('};')
    body.append(f'__attribute__((visibility("default"))) const unsigned se_nt_extra_image_count64={len(spans)}u;')
    (out / 'src' / 'nt_images.c').write_text('\n'.join(body) + '\n')


def _reject_flat_memory_image(path):
    """Refuse a dumped (flat, RVA==offset) memory image.

    pe64.Image translates raw file offsets to VAs through the section table,
    so feeding it a flat memory dump silently shifts every function's code by
    the raw/RVA delta (.text: raw 0x400 vs RVA 0x1000 -> +0xC00 here) and the
    emitted NT bodies implement the WRONG bytes. A file-layout PE ends at its
    last section's raw end; a memory dump carries the whole SizeOfImage, so
    file_size - max(raw_end) is 0 for the original and ~the virtual tail slack
    (0x14fee00 for this game) for a dump. Tolerate small trailing slack
    (certificate table / file alignment), not a second layout.
    """
    import struct
    data_len = os.path.getsize(path)
    with open(path, 'rb') as f:
        head = f.read(0x400)
    if head[:2] != b'MZ':
        raise SystemExit('native_tier64: %s: not an MZ/PE image' % path)
    pe_off = struct.unpack_from('<I', head, 0x3c)[0]
    if pe_off + 24 > len(head) or head[pe_off:pe_off + 4] != b'PE\0\0':
        raise SystemExit('native_tier64: %s: missing PE signature' % path)
    nsec, = struct.unpack_from('<H', head, pe_off + 6)
    optsz, = struct.unpack_from('<H', head, pe_off + 20)
    sec = pe_off + 24 + optsz
    need = sec + 40 * nsec
    with open(path, 'rb') as f:
        hdr = f.read(need)
    raw_end = 0
    for i in range(nsec):
        rs, ra = struct.unpack_from('<II', hdr, sec + 40 * i + 16)
        raw_end = max(raw_end, ra + rs)
    if data_len > raw_end + 0x10000:
        raise SystemExit(
            'native_tier64: %s looks like a FLAT MEMORY IMAGE (file %x > last raw section end %x): '
            'code would be read at RVA==offset while the section table says otherwise, emitting '
            'shifted bodies. Pass the original file-layout executable.' % (path, data_len, raw_end))


def generate(args):
    import multiprocessing as mp
    from pe64 import Image
    out = Path(args.out)
    (out / 'src').mkdir(parents=True, exist_ok=True)
    _reject_flat_memory_image(args.image)
    im = Image(args.image)
    ends = {a: b for a, b, _ in im.unwind_ranges()}
    if args.targets == 'all':
        targets = sorted(ends)
    else:
        targets = sorted({int(x, 16) for x in Path(args.targets).read_text().split() if x.strip()})
    # Chained unwind fragments (UNW_FLAG_CHAININFO) are not functions: their code runs inside the parent's
    # frame and is reached by jumps, so an NT activation for them would take a mid-frame RSP as its entry
    # RSP (rsp0) and push bogus return predictions on its tails (device arm N2d: a prediction miss on the
    # parent's ret, then a silent SE_TARGET). They stay Tier-0 (trampoline tails, like K2).
    chained = set()
    for a, _b, unwind in im.unwind_ranges():
        try:
            flags = im.pe.get_data(unwind - im.base, 1)[0] >> 3
        except Exception:
            continue
        if flags & 4:
            chained.add(a)
    G['chained'] = len(chained)
    targets = [t for t in targets if t not in chained]
    # --redist-nt: prove purity for every pinned redist thunk BEFORE emitting the main units
    # (the import-call tier-0 decision is made per call site at emission time). Fail closed:
    # any verdict other than pure_reg/pure_const leaves the thunk on the turn-bound route.
    redist_purity = []
    if getattr(args, 'redist_nt', False):
        if not args.extra_image:
            raise SystemExit('native_tier64: --redist-nt requires --extra-image (the NT->NT rows resolve '
                             'impl functions from the extra-image units)')
        from redist_purity64 import analyse as _purity_analyse, bound_of as _purity_bound
        seen = set()
        for item in args.extra_image:
            _tag, spec, _im = _extra_image_spec(item)
            if spec['sha256'] in seen:
                continue
            seen.add(spec['sha256'])
            view, _bindings = _extra_bound_view(spec, _im)
            for thunk, (impl, name) in sorted(spec['thunks'].items()):
                b = _purity_bound(view, spec, impl)
                rep = _purity_analyse(view, spec, impl, b)
                redist_purity.append({'tag': _tag, 'thunk': thunk, 'impl': impl, 'name': name,
                                      'verdict': rep.verdict, 'needs_const': rep.needs_const,
                                      'insns': rep.insns, 'reasons': rep.reasons[:4],
                                      'base': spec['image_base'], 'size': spec['size_of_image']})
        G['redist'] = {r['thunk']: r['verdict'] for r in redist_purity}
        G['redist_rows'] = redist_purity
    elif getattr(args, 'redist_subset', False):
        raise SystemExit('native_tier64: --redist-subset requires --redist-nt (the subset is grown '
                         'from the PROVEN pure import-target rows)')
    G['max'] = args.max_instructions
    G['iat'] = iat_slots(im) if args.direct_imports else None
    G['import_stubs'] = import_stubs(im, G['iat']) if G['iat'] else None
    G['vector_fp'] = bool(args.vector_fp)
    G['vfp_stats'] = Counter() if args.vector_fp else None
    G['vector_int'] = bool(getattr(args, 'vector_int', False))
    G['vint_stats'] = Counter() if getattr(args, 'vector_int', False) else None
    if getattr(args, 'abi_v2_pub', False):
        args.abi_v2 = True
    G['abi2_pub'] = bool(getattr(args, 'abi_v2_pub', False))
    G['call_check_split'] = bool(getattr(args, 'call_check_split', False))
    G['inline_budget'] = int(getattr(args, 'inline_leaves', 0) or 0)
    G.pop('inl', None)
    inl_summ = {}
    G['abi2_collect'] = bool(getattr(args, 'abi_v2', False))
    G.pop('abi2', None)

    ctx = mp.get_context('fork')
    # --merge-fragments: chained-fragment ranges keyed by their chain ROOT; installed before
    # the pools fork so build_function/_analyse_one/_emit_one see it. None (default) leaves
    # every decode exactly as today.
    merge = fragment_map(im) if getattr(args, 'merge_fragments', False) else None
    G['merge'] = merge
    G['merged_mode'] = {}
    _init(args.image, args.jumps)
    reasons = Counter()
    eligible, sizes, summ = [], {}, {}
    merged_mode = {}
    G['leaf_targets'] = bool(getattr(args, 'leaf_targets', False))
    G['switch_proofs_path'] = getattr(args, 'switch_proofs', None)
    if G['switch_proofs_path']:
        _init(args.image, args.jumps)   # re-init in the parent so the forked pools see G['switch_root']
    G['itail_fast'] = bool(getattr(args, 'itail_fast', False))
    G['bridge_direct'] = bool(getattr(args, 'bridge_direct', False))
    G['switch_heuristic'] = bool(getattr(args, 'switch_heuristic', False))
    G['switch_relax'] = bool(getattr(args, 'switch_relax', False)) and G['switch_heuristic']
    if getattr(args, 'switch_relax', False) and not G['switch_heuristic']:
        raise SystemExit('native_tier64: --switch-relax requires --switch-heuristic')
    G['switch_lea_base'] = bool(getattr(args, 'switch_lea_base', False)) and G['switch_heuristic']
    G['switch_two_level'] = bool(getattr(args, 'switch_two_level', False)) and G['switch_heuristic']
    G['two_level_exclude'] = (frozenset(int(t, 16) for t in Path(args.switch_two_level_exclude).read_text().split())
                              if getattr(args, 'switch_two_level_exclude', None) else frozenset())
    if getattr(args, 'switch_lea_base', False) and not G['switch_heuristic']:
        raise SystemExit('native_tier64: --switch-lea-base requires --switch-heuristic')
    G['flags_passthrough'] = bool(getattr(args, 'flags_passthrough', False))
    G['test_mem_flags'] = bool(getattr(args, 'test_mem_flags', False))
    G['rep_string_flags'] = bool(getattr(args, 'rep_string_flags', False))
    G.pop('rep_string_flags_sites', None)
    G.pop('test_mem_flags_lookups', None)
    G.pop('switch_relax_stats', None)
    G.pop('switch_relax_last', None)
    G.pop('switch_lea_base_stats', None)
    G.pop('switch_soft_last', None)
    leaf_added, leaf_rounds = [], 0
    with ctx.Pool(args.jobs) as pool:
        todo, seen = list(targets), set(targets)
        starts_sorted = sorted(ends)
        def _in_pdata(t):
            k = bisect.bisect_right(starts_sorted, t)
            return k > 0 and starts_sorted[k - 1] <= t < ends[starts_sorted[k - 1]]
        text_lo = min(starts_sorted) if starts_sorted else 0
        text_hi = max(ends.values()) if ends else 0
        if G['leaf_targets'] and getattr(args, 'data_code_pointers', False):
            # --data-code-pointers (arm N3u census: the remaining turn-bound call-outs are virtual calls / indirect
            # tails into leaf functions reached ONLY through code pointers, e.g. vtables): 8-byte aligned values in
            # .rdata/.data that point into .text at a PLAUSIBLE function start -- 16-byte aligned (MSVC function
            # alignment) OR preceded by int3 (0xCC) / ret (0xC3) padding, the MSVC inter-function filler -- outside
            # every .pdata range and not chained seed the leaf fixpoint. A false candidate is harmless: an NT entry
            # is only entered when control transfers to exactly that address (then it IS code starting there).
            import struct as _st
            seeds = set()
            G['dcp_pad'] = 0
            for sec in im.pe.sections:
                if sec.Name.rstrip(b'\0') in (b'.rdata', b'.data'):
                    d = sec.get_data()
                    for off in range(0, len(d) - 7, 8):
                        v = _st.unpack_from('<Q', d, off)[0]
                        if not (text_lo <= v < text_hi) or v in seen or v in chained or _in_pdata(v):
                            continue
                        if not (v & 15):
                            seeds.add(v)
                            continue
                        # not 16-byte aligned: accept iff the preceding byte is int3/ret padding
                        try:
                            prev = im.read(v - 1, 1)[0]
                        except ValueError:
                            continue
                        if prev in (0xCC, 0xC3):
                            seeds.add(v)
                            G['dcp_pad'] += 1
            seeds = sorted(seeds)
            G['data_seeds'] = len(seeds)
            seen.update(seeds)
            leaf_added.extend(seeds)
            todo = todo + seeds
        if G['leaf_targets'] and getattr(args, 'lea_code_pointers', False):
            # --lea-code-pointers (Odin 3 ntdiag census 2026-11-24, Whiterun: 72 % of the top JobThread burst
            # fixes were leaf functions with NO pointer in .rdata/.data - job/callback functions whose address is
            # formed in code by a RIP-relative LEA and stored into a job record at run time). Every
            # `lea r64, [rip+disp32]` (REX.W 48/4C, 8D, ModRM mod=00 rm=101) in .text whose target passes the SAME
            # plausibility filter as --data-code-pointers seeds the leaf fixpoint. The byte scan may also hit
            # non-instruction offsets; a false candidate is harmless for the same reason as above (an NT entry
            # is only entered on a control transfer to exactly that address) and an unliftable one is dropped.
            import re as _re, struct as _st
            lseeds = set()
            G['lea_pad'] = 0
            for sec in im.pe.sections:
                if not sec.Name.rstrip(b'\0').startswith(b'.text'):
                    continue
                d = sec.get_data()
                sva = im.base + sec.VirtualAddress
                for m in _re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]', d):
                    off = m.start()
                    if off + 7 > len(d):
                        continue
                    v = sva + off + 7 + _st.unpack_from('<i', d, off + 3)[0]
                    if not (text_lo <= v < text_hi) or v in seen or v in lseeds or v in chained or _in_pdata(v):
                        continue
                    if not (v & 15):
                        lseeds.add(v)
                        continue
                    try:
                        prev = im.read(v - 1, 1)[0]
                    except ValueError:
                        continue
                    if prev in (0xCC, 0xC3):
                        lseeds.add(v)
                        G['lea_pad'] += 1
            lseeds = sorted(lseeds)
            G['lea_seeds'] = len(lseeds)
            seen.update(lseeds)
            leaf_added.extend(lseeds)
            todo = todo + lseeds
        if G['leaf_targets'] and getattr(args, 'extra_seeds', None):
            # --extra-seeds FILE: whitespace-separated hex VAs that a device census (se64.ntdiag `ntdtf` keys)
            # OBSERVED as dispatcher targets leaving NT, e.g. switch cases of an unproven two-level MSVC table
            # (0x1401d31f9 in 0x1401d31c0). Observed control-transfer targets ARE code starts, so the alignment/
            # padding filter is not applied; the structural rules stay (in .text, outside .pdata, not chained).
            xs, xskip = [], 0
            for tok in Path(args.extra_seeds).read_text().split():
                v = int(tok, 16)
                if not (text_lo <= v < text_hi) or v in chained or _in_pdata(v):
                    xskip += 1
                    continue
                if v in seen:
                    continue
                seen.add(v)
                xs.append(v)
            xs.sort()
            G['extra_seeds'], G['extra_seeds_skipped'] = len(xs), xskip
            leaf_added.extend(xs)
            todo = todo + xs
        while todo:
            found_all = set()
            for res in pool.imap_unordered(_analyse_one, todo, chunksize=32):
                target, ok, reason, n = res[:4]
                if ok:
                    eligible.append(target)
                    sizes[target] = n
                    if G['leaf_targets'] and res[4]:
                        found_all |= res[4]
                    if G.get('abi2_collect') and res[5] is not None:
                        summ[target] = res[5]
                    if merge is not None and res[6] is not None:
                        merged_mode[target] = res[6]
                    if G['inline_budget'] and res[7] is not None:
                        inl_summ[target] = res[7]
                else:
                    reasons[reason.split(':')[0] if reason.startswith('lift') else reason] += 1
            if not G['leaf_targets']:
                break
            # R21 N3s census: leaf functions (no .pdata, x64 leaf rule) were never NT targets, so every call to
            # them left NT through se_call under the turn (~500k call-outs/s in-world). A discovered direct
            # call/tail target that lies in .text, outside every .pdata range and is not a chained fragment
            # becomes a target; build_function bounds it at the next unwind start (the Tier-0 body rule).
            nxt = sorted(t for t in found_all if t not in seen and text_lo <= t < text_hi
                         and t not in chained and not _in_pdata(t))
            seen.update(nxt)
            leaf_added.extend(nxt)
            leaf_rounds += 1
            todo = nxt
    G['leaf_added'], G['leaf_rounds'] = len(leaf_added), leaf_rounds
    eligible.sort()
    G['nt_set'] = set(eligible)
    # publish the analysis-phase merge decisions BEFORE the emission pool forks, so
    # _emit_one rebuilds exactly the shape that was proven eligible (mode 0 = unmerged
    # fallback, 1 = merged; targets without a mode are not fragment roots).
    G['merged_mode'] = dict(merged_mode)
    abi2_stats = Counter()
    if getattr(args, 'abi_v2', False):
        # Greatest fixpoint over the FINAL eligible set: leaves found in later fixpoint
        # rounds and data-pointer seeds have summaries too, so calls TO them are proven
        # exactly like calls to .pdata functions.
        G['abi2'] = _abi2_fixpoint(summ, set(eligible), abi2_stats)
    else:
        G['abi2'] = None

    engfixes_verified = {}
    if getattr(args, 'engfixes', False):
        engfixes_verified = verify_engfixes_image(im.read)
        for ef_t in engfixes_verified:
            inl_summ.pop(ef_t, None)
    mnfixes_main = {}
    if getattr(args, 'mnfixes', False):
        try:
            mnfixes_main = verify_mnfixes_image(None, im.read)
        except ValueError as e:
            raise SystemExit(f'native_tier64: {e}')
        clash = sorted(set(mnfixes_main) & (set(engfixes_verified) | set(CTDFIXES_SPECS)))
        if clash:
            # Targets already wrapped by --engfixes/--ctdfixes keep that wrapper (the
            # pre-9a43fc5 behaviour); --mnfixes wraps only the remaining targets.
            print('native_tier64: --mnfixes skipping targets owned by --engfixes/--ctdfixes: '
                  + ', '.join(hex(x) for x in clash), file=sys.stderr)
            for mf_t in clash:
                mnfixes_main.pop(mf_t, None)
        for mf_t in mnfixes_main:
            inl_summ.pop(mf_t, None)
    ctdfixes_pins = 0
    if getattr(args, 'ctdfixes', False):
        try:
            ctdfixes_pins = verify_ctdfixes_image(im.read)
        except ValueError as e:
            raise SystemExit(f'native_tier64: {e}')
        for t in CTDFIXES_SPECS:
            inl_summ.pop(t, None)
    if engfixes_verified and getattr(args, 'ctdfixes', False):
        overlap = sorted(set(engfixes_verified) & set(CTDFIXES_SPECS))
        if overlap:
            raise SystemExit('native_tier64: --engfixes and --ctdfixes target collision: ' + ', '.join(hex(x) for x in overlap))
    G['inl'] = dict(inl_summ) if G['inline_budget'] else None
    texts, extras_all, emit_fail, callees_all = {}, {}, Counter(), {}
    v2_tot = [0, 0]
    inl_sites = 0
    with ctx.Pool(args.jobs) as pool:
        for target, text, reason, callees, extras, v2 in pool.imap_unordered(_emit_one, eligible, chunksize=16):
            if text is None:
                emit_fail[reason] += 1
                continue
            texts[target] = text
            extras_all[target] = extras
            callees_all[target] = callees
            v2_tot[0] += v2[0]
            v2_tot[1] += v2[1]
            if len(v2) > 2:
                inl_sites += v2[2]
    # --tso per-access-class privatization (textual post-pass; default off leaves texts untouched)
    tso_stats = Counter()
    if args.tso.endswith('-class') or args.tso.endswith('-class-ro'):
        ranges = ro_ranges(im) if args.tso.endswith('-class-ro') else ()
        for t in texts:
            texts[t], st = privatize_text(texts[t], ranges)
            tso_stats.update(st)
    engfixes_wrapped = []
    if engfixes_verified:
        for ef_t, kernel in sorted(engfixes_verified.items()):
            if ef_t in texts:
                texts[ef_t] = wrap_engfixes_body(ef_t, texts[ef_t], kernel)
                prev_ext = [h for h in extras_all[ef_t].split(',') if h]
                hdr = 'nt_lz4zlib64.h' if ef_t in LZ4ZLIB_SPECS else 'nt_engfixes64.h'
                if hdr not in prev_ext:
                    prev_ext.append(hdr)
                extras_all[ef_t] = ','.join(prev_ext)
                engfixes_wrapped.append(f'0x{ef_t:x}')
    mnfixes_main_wrapped = []
    for mf_t, kernel in sorted(mnfixes_main.items()):
        if mf_t not in texts:
            raise SystemExit(f'native_tier64: --mnfixes target 0x{mf_t:x} not emitted')
        texts[mf_t] = wrap_mnfixes_body(mf_t, texts[mf_t], kernel)
        ext = [h for h in extras_all[mf_t].split(',') if h]
        if 'nt_mnfix64.h' not in ext:
            ext.append('nt_mnfix64.h')
        extras_all[mf_t] = ','.join(ext)
        mnfixes_main_wrapped.append(f'0x{mf_t:x}')
    ctdfixes_applied = []
    if getattr(args, 'ctdfixes', False):
        for t, spec in sorted(CTDFIXES_SPECS.items()):
            if t not in texts:
                continue
            texts[t] = patch_ctdfixes_body(t, texts[t])
            cur_ex = [h for h in extras_all[t].split(',') if h]
            if 'se64_ctdfixes64.h' not in cur_ex:
                cur_ex.append('se64_ctdfixes64.h')
            extras_all[t] = ','.join(cur_ex)
            ctdfixes_applied.append({'target': hex(t), 'name': spec['name'], 'mode': spec['mode']})
        if not ctdfixes_applied:
            raise SystemExit('native_tier64: --ctdfixes verified pins but 0 target functions were emitted')
    final = sorted(texts)
    if set(final) != set(eligible):
        raise SystemExit('emission failed after a successful trial emission: %r' % emit_fail.most_common(5))
    dropped = []
    units, cur, cur_n = [], [], 0
    for t in final:
        cur.append(t)
        cur_n += sizes.get(t, 1)
        if cur_n >= args.unit_instructions:
            units.append(cur)
            cur, cur_n = [], 0
    if cur:
        units.append(cur)
    names = []
    for k, members in enumerate(units):
        hdrs = sorted({h for t in members for h in extras_all[t].split(',') if h})
        body = ['#include "native_tier64.h"']
        if args.direct_imports:
            body.append('#include "nt_import_table64.h"')
        if G.get('redist'):
            body.append('#include "nt_redist64.h"')  # SeImpFn64 + se64_nt_import64
        body += [f'#include "{h}"' for h in hdrs]
        decl = sorted(set().union(*[callees_all[m] for m in members]) - set(members))
        body.append('\n'.join(f'int {nt_name(t)}(SeCpu*);' for t in decl))
        body.append('\n'.join(f'int {nt_name(t)}(SeCpu*);' for t in members))
        body += [texts[t] for t in members]
        data = '\n'.join(body) + '\n'
        name = f'nt_unit_{k:04d}.c'
        p = out / 'src' / name
        if not p.is_file() or p.read_text() != data:
            p.write_text(data)
        names.append(name)
    table = ['#include "native_tier64.h"', '#include "native_tier_table64.h"']
    table.append('\n'.join(f'int {nt_name(t)}(SeCpu*);' for t in final))
    table.append('const SeNtEntry64 se_nt_entries64[]={')
    table.append(',\n'.join(f'{{UINT64_C(0x{t:x}),{nt_name(t)}}}' for t in final))
    table.append('};')
    table.append(f'const unsigned se_nt_entry_count64={len(final)}u;')
    lo = min(final) & ~15
    nb = ((max(final) - lo) >> 4) + 1
    bucket = [0] * nb
    for i, e in enumerate(final):
        k = (e - lo) >> 4
        if not bucket[k]:
            bucket[k] = i + 1
    hid = '__attribute__((visibility("hidden")))'
    table.append(f'{hid} const uint64_t se_nt_bucket_lo64=UINT64_C(0x{lo:x});')
    table.append(f'{hid} const uint64_t se_nt_bucket_count64={nb}u;')
    table.append(f'{hid} const uint32_t se_nt_fn_count64={len(final)}u;')
    table.append(f'{hid} const uint64_t se_nt_entry_addr64[]={{' + ','.join(f'0x{e:x}' for e in final) + '};')
    table.append(f'{hid} const SeNtFn64 se_nt_entry_fn64[]={{' + ','.join(nt_name(e) for e in final) + '};')
    table.append(f'{hid} const uint32_t se_nt_bucket64[]={{' + ','.join(str(b) for b in bucket) + '};')
    (out / 'src' / 'nt_table.c').write_text('\n'.join(table) + '\n')
    if merge is not None or getattr(args, 'frag_table', False):
        # Fragment ranges for the runtime tail-dispatch diagnostic (sorted by lo, binary search;
        # weak defaults in native_tier_rt64.c keep the runtime linkable without this table).
        frs = merge if merge is not None else fragment_map(im)
        rows64 = sorted((lo, hi, root) for root, ranges in frs.items() for lo, hi in ranges)
        fragc = ['#include "nt_frag64.h"',
                 '/* Chained unwind fragment ranges (UNW_FLAG_CHAININFO): code of their root '
                 'function placed elsewhere; diagnostic classification of nt_tail_dispatch64 '
                 'targets (SE64_NT_FRAGCOUNT=1). Generated data only - never game bytes. */',
                 f'{hid} const SeNtFragRange64 se_nt_frag_ranges64[]={{'
                 + ','.join(f'{{UINT64_C(0x{lo:x}),UINT64_C(0x{hi:x}),UINT64_C(0x{root:x})}}'
                            for lo, hi, root in rows64) + '};',
                 f'{hid} const unsigned se_nt_frag_count64={len(rows64)}u;']
        (out / 'src' / 'nt_frag.c').write_text('\n'.join(fragc) + '\n')
    if args.tso != 'off' or args.vector_fp or getattr(args, 'vector_int', False):
        # Variant header shadows the repo header for every unit in out/src (quote-include
        # resolves to the including file's directory first). The repo header stays plain.
        (out / 'src' / 'native_tier64.h').write_text(
            header64((HERE / 'runtime.h').read_text(), tso=args.tso, unaligned=args.tso_unaligned,
                     vector_fp=bool(args.vector_fp), vector_int=bool(getattr(args, 'vector_int', False))))
    extra_reports = []
    if getattr(args, 'extra_image', None):
        if not args.image:
            raise SystemExit('native_tier64: --extra-image requires --image (merged single-library build: the '
                             'per-image units reference the main table symbols of native_tier64.h)')
        ans = [_analyse_extra_image(item, args, ctx) for item in args.extra_image]
        keep_by_tag = None
        if getattr(args, 'redist_subset', False):
            keep_by_tag, _closure_added = _redist_subset_closure(ans, args, ctx)
        for a in ans:
            extra_reports.append(_emit_extra_image(a, args, out, ctx,
                                                   keep=(keep_by_tag or {}).get(a['tag'])))
        extra_reports = [r for r in extra_reports if not r.get('skipped_empty_subset')]
        _write_extra_descriptor(out, extra_reports)
        if getattr(args, 'redist_nt', False):
            redist_rows = _write_redist_nt(out, redist_purity, extra_reports, guard=getattr(args, 'redist_guard', False))
        else:
            redist_rows = []
        # generation-time mirror of the driver's arming validation: extra ranges must not
        # overlap the main table range either (an overlap would shadow main-table lookups).
        for r in extra_reports:
            if not (int(r['hi'], 16) <= min(final) or int(r['lo'], 16) > max(final)):
                raise SystemExit('native_tier64: extra image %s range [%s,%s) overlaps the main table range'
                                 % (r['name'], r['lo'], r['hi']))
    report = {'targets': len(targets), 'chained_fragments_excluded': G.get('chained', 0), 'eligible': len(eligible), 'emitted': len(final),
              'direct_imports': args.direct_imports,
              'direct_import_calls': sum(t.count('se64_nt_import64(') for t in texts.values()),
              'instructions_emitted': sum(sizes[t] for t in final), 'instructions_total_eligible': sum(sizes.values()),
              'ineligible': reasons.most_common(), 'emit_fail': emit_fail.most_common(), 'units': len(names),
              'dropped': len(dropped)}
    if merge is not None or getattr(args, 'frag_table', False):
        report['frag_table'] = {'ranges': len(rows64), 'roots': len(frs)}
    if merge is not None:
        merged_roots = [t for t, m in merged_mode.items() if m in (1, 2)]
        report['merge_fragments'] = {
            'roots_merged': len(merged_roots),
            'roots_fallback_unmerged': sum(1 for m in merged_mode.values() if m == 0),
            'fragment_ranges_merged': sum(len(merge[t]) for t in merged_roots if t in merge),
            'instructions_merged_functions': sum(sizes.get(t, 0) for t in merged_roots)}
        if getattr(args, 'switch_relax', False):
            report['merge_fragments']['roots_merged_relaxed_shape'] = sum(1 for m in merged_mode.values() if m == 1)
            report['merge_fragments']['roots_merged_strict_fallback'] = sum(1 for m in merged_mode.values() if m == 2)
    if getattr(args, 'leaf_targets', False):
        report['leaf_targets'] = {'added': G.get('leaf_added', 0), 'rounds': G.get('leaf_rounds', 0), 'data_seeds': G.get('data_seeds', 0),
                                  'data_seeds_pad': G.get('dcp_pad', 0),
                                  **({'lea_seeds': G.get('lea_seeds', 0), 'lea_seeds_pad': G.get('lea_pad', 0)} if getattr(args, 'lea_code_pointers', False) else {}),
                                  **({'extra_seeds': G.get('extra_seeds', 0), 'extra_seeds_skipped': G.get('extra_seeds_skipped', 0)} if getattr(args, 'extra_seeds', None) else {}),
                                  'eligible_leaves': sum(1 for t in eligible if t not in ends)}
    if extra_reports:
        report['extra_images'] = extra_reports
    if redist_purity:
        report['redist_nt'] = {
            'rows': [{'name': r['name'], 'thunk': hex(r['thunk']), 'impl': hex(r['impl']),
                      'verdict': r['verdict']} for r in redist_rows],
            'dropped': [{'name': r['name'], 'thunk': hex(r['thunk']), 'verdict': r['verdict'],
                         'reasons': r['reasons']}
                        for r in redist_purity if r not in redist_rows]}
    if args.tso != 'off':
        report['tso'] = {'mode': args.tso, 'unaligned': args.tso_unaligned,
                         'sites': dict(sorted(tso_stats.items())) or
                                  {'note': 'no per-class privatization in this mode'}}
    if args.vector_fp:
        # site counts are collected in the worker processes; recount from the emitted bodies
        vfp_counts = Counter(re.findall(r'sn_vfp_[a-z0-9]+\(c,va,vb\)', '\n'.join(texts.values())))
        report['vector_fp'] = {'sites': dict(sorted(vfp_counts.items()))}
    if getattr(args, 'switch_relax', False):
        # per-worker discovery stats do not cross the fork boundary (vector_fp precedent);
        # the emitted bodies carry the observable: ijmp switches with at least one local case
        # vs bare default-only switches (the dispatcher route).
        all_text = '\n'.join(texts.values())
        report['switch_relax'] = {
            'enabled': True,
            'ijmp_switches_with_cases': len(re.findall(r'switch\(t\)\{case ', all_text)),
            'ijmp_switches_default_only': len(re.findall(r'switch\(t\)\{default:', all_text)),
        }
    if getattr(args, 'switch_lea_base', False):
        # the emitted bodies carry the observable (like switch_relax: the per-worker
        # discovery stats do not cross the fork boundary)
        all_text = '\n'.join(texts.values())
        report['switch_lea_base'] = {
            'enabled': True,
            'ijmp_switches_with_cases': len(re.findall(r'switch\(t\)\{case ', all_text)),
            'ijmp_switches_default_only': len(re.findall(r'switch\(t\)\{default:', all_text)),
        }
    if getattr(args, 'flags_passthrough', False):
        report['flags_passthrough'] = {
            'enabled': True,
            'ineligible_flags_after_call': sum(n for r, n in reasons.most_common() if r == 'flags live after call'),
        }
    if getattr(args, 'test_mem_flags', False):
        # the counter is fork-local per analyse call (vector_fp precedent: per-worker
        # discovery stats do not cross the fork boundary), so it counts model lookups in
        # the parent only when the parent analyses; the emitted output is the real
        # observable (the newly eligible units) and the ineligible list above shows the
        # guard mass that disappeared.
        report['test_mem_flags'] = {
            'enabled': True,
            'parent_model_lookups': G.get('test_mem_flags_lookups', 0),
            'ineligible_flags_after_call': sum(n for r, n in reasons.most_common() if r == 'flags live after call'),
            'ineligible_flags_live_in': sum(n for r, n in reasons.most_common() if r == 'flags live-in'),
        }
    if getattr(args, 'rep_string_flags', False):
        # same shape as test_mem_flags: the skip counter is parent-only under the fork
        # pools; the real observables are the newly eligible units and the residual
        # ineligible flag-reader counts.
        report['rep_string_flags'] = {
            'enabled': True,
            'parent_model_skips': G.get('rep_string_flags_sites', 0),
            'ineligible_flags_after_call': sum(n for r, n in reasons.most_common() if r == 'flags live after call'),
            'ineligible_flags_live_in': sum(n for r, n in reasons.most_common() if r == 'flags live-in'),
        }
    if getattr(args, 'vector_int', False):
        all_txt = '\n'.join(texts.values())
        vi_fast = Counter(re.findall(r'if\(!sn_v(?:perm|int|msk)\(', all_txt))
        vi_slow = Counter(('sn_vfp_' + k) for k in
                          re.findall(r'if\(!sn_vfp_(minmax|cmpps)\(', all_txt))
        report['vector_int'] = {'sites': dict(sorted((vi_fast + vi_slow).items()))}
    if getattr(args, 'abi_v2', False):
        report['abi_v2'] = {'functions_with_summary': abi2_stats.get('functions_with_summary', 0),
                            'pre_nonempty': abi2_stats.get('pre_nonempty', 0),
                            'pre_units': abi2_stats.get('pre_units', 0),
                            'v2_sites': v2_tot[0], 'rel_units_skipped': v2_tot[1]}
    if G.get('inline_budget'):
        report['inline_leaves'] = {'budget': G['inline_budget'], 'leaves': len(inl_summ), 'sites': inl_sites}
    if mnfixes_main_wrapped:
        report['mnfixes_main'] = mnfixes_main_wrapped
    if engfixes_verified:
        report['engfixes'] = {'verified': len(engfixes_verified), 'wrapped': engfixes_wrapped}
    if getattr(args, 'ctdfixes', False):
        report['ctdfixes'] = {'pins_verified': ctdfixes_pins, 'applied': ctdfixes_applied}
    (out / 'report.json').write_text(json.dumps(report, indent=1))
    print(json.dumps({k: v for k, v in report.items() if k not in ('ineligible',)}))
    for r, n in reasons.most_common(15):
        print(f'{n:7d}  {r}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
