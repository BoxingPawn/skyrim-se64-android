/* x87 FPU side state + exact extF80 semantics (softfloat 8086-SSE specialization,
 * SOFTFLOAT_FAST_INT64 API: extF80_* by-value functions + extF80_roundingPrecision).
 *
 * LAYOUT: SeCpu (runtime.h) is NOT modified. The x87 state lives in a per-host-thread
 * bank keyed by the owning SeCpu pointer: bodies only ever receive SeCpu*, and the two
 * pointer slots inside SeCpu are owned (platform_context: thread64.h providers Context;
 * execution_context: execution.h cooperative turns), so no free slot exists. Multiple
 * SeCpu interleaved on one host thread (execution turns) each keep their own state via
 * the owner check; a forked copy starts from the reset state (documented deviation).
 *
 * PROFILE (verified bit-exact vs native x86-64 fxsave/fxrstor oracle, check_x87_64.c):
 * masked-exception execution only (any FSW exception bit that its FCW mask bit does not
 * mask is an explicit SE_TARGET stop with the state unmutated); x87 stack overflow/
 * underflow (tag word) are explicit stops (native sets SF+IE and continues with
 * indefinite under masked CWs - the oracle accepts these as stops); fnsave/frstor/
 * fnstenv/fldenv stop (FPU instruction/data pointer fields not modeled); f2xm1 stops
 * (transcendental not bit-portable). C1 (round direction) is not modeled. PC (24/53)
 * is exact via softfloat extF80_roundingPrecision (single rounding, like hardware).
 * Denormal/pseudo-denormal operands raise DE; unnormal/pseudo-zero/pseudo-infinity
 * operands raise IE and produce QNaN indefinite under masked CWs, like the Pentium+
 * FPU. FIST/FST/FBSTP masked-indefinite stores follow the SDM. */
#ifndef SE_X87_64_H
#define SE_X87_64_H
#include "runtime.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <pthread.h>
#ifndef THREAD_LOCAL
#define THREAD_LOCAL _Thread_local
#endif
/* SOFTFLOAT API, SELF-CONTAINED: bodies are compiled by body_coordinator in a
 * per-body directory that contains only runtime.h/body_abi64.h + the extension
 * headers - there is no softfloat include path, so the required declarations
 * are embedded verbatim from the vendored softfloat.h/softfloat_types.h
 * (release 3e, SOFTFLOAT_FAST_INT64 by-value API). The softfloat archives that
 * every driver build links (se64-fp64 host/softfloat.a and arm/softfloat.a)
 * define the state globals as TLS (readelf: STT_TLS), hence _Thread_local.
 * The softfloat_h include guard keeps a TU that includes the real softfloat.h
 * first conflict-free (see check_x87_64.c, which links the real archive). */
#ifndef softfloat_h
#define softfloat_h 1
#include <stdbool.h>
#include <stdint.h>
#ifndef THREAD_LOCAL
#define THREAD_LOCAL _Thread_local
#endif
typedef struct { uint16_t v; } float16_t;
typedef struct { uint32_t v; } float32_t;
typedef struct { uint64_t v; } float64_t;
#if defined(LITTLEENDIAN) || (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
struct extFloat80M { uint64_t signif; uint16_t signExp; };
#else
struct extFloat80M { uint16_t signExp; uint64_t signif; };
#endif
typedef struct extFloat80M extFloat80_t;
extern THREAD_LOCAL uint_fast8_t softfloat_detectTininess;
enum {
    softfloat_tininess_beforeRounding = 0,
    softfloat_tininess_afterRounding  = 1
};
extern THREAD_LOCAL uint_fast8_t softfloat_roundingMode;
enum {
    softfloat_round_near_even   = 0,
    softfloat_round_minMag      = 1,
    softfloat_round_min         = 2,
    softfloat_round_max         = 3,
    softfloat_round_near_maxMag = 4,
    softfloat_round_odd         = 6
};
extern THREAD_LOCAL uint_fast8_t softfloat_exceptionFlags;
typedef enum {
    softfloat_flag_inexact   =  1,
    softfloat_flag_underflow =  2,
    softfloat_flag_overflow  =  4,
    softfloat_flag_infinite  =  8,
    softfloat_flag_invalid   = 16
} exceptionFlag_t;
void softfloat_raiseFlags( uint_fast8_t );
extFloat80_t i64_to_extF80( int64_t );
extFloat80_t f32_to_extF80( float32_t );
extFloat80_t f64_to_extF80( float64_t );
extFloat80_t extF80_add( extFloat80_t, extFloat80_t );
extFloat80_t extF80_sub( extFloat80_t, extFloat80_t );
extFloat80_t extF80_mul( extFloat80_t, extFloat80_t );
extFloat80_t extF80_div( extFloat80_t, extFloat80_t );
bool extF80_eq( extFloat80_t, extFloat80_t );
bool extF80_lt( extFloat80_t, extFloat80_t );
extFloat80_t extF80_roundToInt( extFloat80_t, uint_fast8_t, bool );
float32_t extF80_to_f32( extFloat80_t );
float64_t extF80_to_f64( extFloat80_t );
int_fast32_t extF80_to_i32( extFloat80_t, uint_fast8_t, bool );
int_fast64_t extF80_to_i64( extFloat80_t, uint_fast8_t, bool );
extern THREAD_LOCAL uint_fast8_t extF80_roundingPrecision;
#endif

enum { SE_X87_ADD, SE_X87_SUB, SE_X87_SUBR, SE_X87_MUL, SE_X87_DIV, SE_X87_DIVR };
#define SE_X87_IE 1u
#define SE_X87_DE 2u
#define SE_X87_ZE 4u
#define SE_X87_OE 8u
#define SE_X87_UE 16u
#define SE_X87_PE 32u

typedef struct SeX87State {
    extFloat80_t r[8]; /* physical R0..R7; st(i) = r[(TOP+i)&7] */
    uint16_t cw, sw, tw; /* control, status (TOP in bits 11..13), tag word */
    struct SeCpu *owner;
} SeX87State;

/* Preserve the inline fast path and prefix identities. Additional CPU owners
 * grow stable nodes, freed at native-thread exit; no eight-owner ceiling. */
static THREAD_LOCAL SeX87State se_x87_bank[8];
typedef struct SeX87Extra64{SeX87State state;struct SeX87Extra64*next;}SeX87Extra64;
static pthread_key_t se_x87_extra_key64;
static pthread_once_t se_x87_extra_once64=PTHREAD_ONCE_INIT;
static int se_x87_extra_error64;
static void se_x87_extra_destroy64(void*raw){
 SeX87Extra64*n=raw;while(n){SeX87Extra64*next=n->next;free(n);n=next;}
}
static void se_x87_extra_init64(void){se_x87_extra_error64=pthread_key_create(&se_x87_extra_key64,se_x87_extra_destroy64);}
static inline SeX87State*se_x87_storage_stop64(SeCpu*c){
 fprintf(stderr,"se64_unsupported profile=x87_native_state_storage rip=0x%llx\n",(unsigned long long)c->rip);c->error=SE_TARGET;return NULL;
}
static inline SeX87State *se_x87(SeCpu *c) {
    SeX87State *fresh = 0;
    for (unsigned i = 0; i < 8; ++i) {
        SeX87State *s = &se_x87_bank[i];
        if (s->owner == c) return s;
        if (!s->owner && !fresh) fresh = s;
    }
    if (!fresh) {
        if(pthread_once(&se_x87_extra_once64,se_x87_extra_init64)||se_x87_extra_error64){return se_x87_storage_stop64(c);}
        SeX87Extra64*head=pthread_getspecific(se_x87_extra_key64);
        for(SeX87Extra64*n=head;n;n=n->next)if(n->state.owner==c)return &n->state;
        SeX87Extra64*n=calloc(1,sizeof(*n));if(!n){return se_x87_storage_stop64(c);}
        n->next=head;
        if(pthread_setspecific(se_x87_extra_key64,n)){free(n);return se_x87_storage_stop64(c);}
        fresh=&n->state;
    }
    fresh->owner = c; fresh->cw = 0x037f; fresh->sw = 0; fresh->tw = 0xffff; /* fninit */
    memset(fresh->r, 0, sizeof fresh->r);
    return fresh;
}

static inline uint8_t se_x87_sf_round(uint16_t cw) {
    static const uint8_t m[4] = {softfloat_round_near_even, softfloat_round_min,
                                 softfloat_round_max, softfloat_round_minMag};
    return m[(cw >> 10) & 3];
}
/* x87 PC field -> softfloat extF80_roundingPrecision (single hardware-like rounding). */
static inline void se_x87_set_pc(uint16_t cw) {
    static const uint8_t m[4] = {32, 0, 64, 80}; /* PC 00=24b 10=53b 11=64b */
    uint8_t p = m[(cw >> 8) & 3];
    extF80_roundingPrecision = p ? p : 80;
}
static inline uint32_t se_x87_xflags(void) { /* softfloat flags -> x87 FSW bits */
    uint32_t f = softfloat_exceptionFlags, out = 0;
    if (f & softfloat_flag_invalid) out |= SE_X87_IE;
    if (f & softfloat_flag_infinite) out |= SE_X87_ZE;
    if (f & softfloat_flag_overflow) out |= SE_X87_OE;
    if (f & softfloat_flag_underflow) out |= SE_X87_UE;
    if (f & softfloat_flag_inexact) out |= SE_X87_PE;
    return out;
}
static inline int se_x87_commit(SeCpu *c, SeX87State *s, uint32_t flags) {
    /* x87 priority: DE is signaled only when no higher-priority exception (IE, ZE)
     * accompanies it on the same instruction (native-evidenced: FDIVR 0/denormal ->
     * ZE only; QNaN compare -> IE only; denormal FADD -> DE+PE coexist). */
    if (flags & (SE_X87_IE | SE_X87_ZE)) flags &= ~SE_X87_DE;
    if (flags & ~(uint32_t)s->cw & 0x3fu) return c->error = SE_TARGET; /* unmasked: stop, no mutation */
    s->sw = (uint16_t)(s->sw | flags);
    return SE_OK;
}
static inline int se_x87_pop(SeCpu *c, SeX87State *s) {
    unsigned top = (s->sw >> 11) & 7;
    if ((s->tw >> (top * 2)) & 3) return c->error = SE_TARGET; /* pop of empty: stop */
    s->tw |= (uint16_t)(3u << (top * 2));
    s->sw = (uint16_t)((s->sw & ~0x3800u) | (((top + 1) & 7) << 11)); /* pop increments TOP */
    return SE_OK;
}
static inline int se_x87_push(SeCpu *c, SeX87State *s, const extFloat80_t *v) {
    unsigned top = ((s->sw >> 11) + 7) & 7;
    if (!((s->tw >> (top * 2)) & 3)) return c->error = SE_TARGET; /* overflow: stop */
    s->r[top] = *v; s->tw &= (uint16_t)~(3u << (top * 2));
    s->sw = (uint16_t)((s->sw & ~0x3800u) | (top << 11));
    return SE_OK;
}
static inline void se_x87_valid(SeX87State *s, unsigned idx) {
    s->tw &= (uint16_t)~(3u << (idx * 2));
}
static inline int se_x87_req(SeCpu *c, SeX87State *s, unsigned idx) { /* stop on empty register */
    if ((s->tw >> (idx * 2)) & 3) return c->error = SE_TARGET;
    return SE_OK;
}
/* NaN predicates per softfloat 8086-SSE specialize.h (integer bit 63 ignored). */
static inline int se_x87_is_nan(const extFloat80_t *v) {
    return (v->signExp & 0x7fff) == 0x7fff && (v->signif & UINT64_C(0x7fffffffffffffff)) != 0;
}
static inline int se_x87_is_snan(const extFloat80_t *v) {
    return (v->signExp & 0x7fff) == 0x7fff && !(v->signif & UINT64_C(0x4000000000000000))
           && (v->signif & UINT64_C(0x3fffffffffffffff)) != 0;
}
static inline extFloat80_t se_x87_indef(void) { /* x87 QNaN floating-point indefinite */
    extFloat80_t v;
    v.signif = UINT64_C(0xc000000000000000); v.signExp = 0xffff; /* negative QNaN indefinite */
    return v;
}

/* Classify one operand for arithmetic/compare/convert use. Returns FSW bits to raise
 * now (DE for denormal/pseudo-denormal sources); *bad marks the unsupported encodings
 * the Pentium+ FPU treats as invalid: unnormal (0<exp<0x7fff, int bit clear) incl.
 * pseudo-zero, and pseudo-infinity (exp 0x7fff, int bit clear, rest zero). The value is
 * passed through unchanged: softfloat handles denormals/pseudo-denormals/NaNs exactly
 * (denormal exponent 0 is aligned as 1 with the explicit significand). */
static inline uint32_t se_x87_prep(extFloat80_t *io, int *bad) {
    uint16_t e = io->signExp;
    uint64_t s = io->signif;
    *bad = 0;
    if (e == 0x7fff) {
        if (!(s >> 63)) *bad = 1; /* pseudo-NaN / pseudo-infinity: IE + indefinite */
        return 0;                 /* NaN with integer bit set, or infinity: softfloat matches */
    }
    if (e == 0) {
        if (!s) return 0;
        /* pseudo-denormal (integer bit set) is the same value as a normal with
         * exponent 1: normalize so softfloat's arithmetic sees a normal register */
        if (s >> 63) io->signExp = (uint16_t)((e & 0x8000) | 1);
        return SE_X87_DE; /* denormal / pseudo-denormal operand: DE */
    }
    if (!(s >> 63)) { *bad = 1; return 0; } /* unnormal / pseudo-zero: IE + indefinite */
    return 0; /* normal */
}

/* Arithmetic core: a OP b (Intel order: dst OP src). On *bad operands the masked result
 * is QNaN indefinite with IE. Precision control applies (24/53/64 bits, one rounding). */
static inline uint32_t se_x87_arith(SeX87State *s, unsigned op, extFloat80_t a, extFloat80_t b,
                                    extFloat80_t *out) {
    int bada, badb;
    uint32_t flags = se_x87_prep(&a, &bada) | se_x87_prep(&b, &badb);
    if (bada | badb) { *out = se_x87_indef(); return (flags | SE_X87_IE) & ~SE_X87_DE; }
    if (se_x87_is_nan(&a) || se_x87_is_nan(&b)) flags &= ~SE_X87_DE; /* NaN operand absorbs: no DE */
    int nanop = se_x87_is_nan(&a) || se_x87_is_nan(&b);
    softfloat_roundingMode = se_x87_sf_round(s->cw);
    softfloat_exceptionFlags = 0;
    switch (op) {
    case SE_X87_ADD:  *out = extF80_add(a, b); break;
    case SE_X87_SUB:  *out = extF80_sub(a, b); break;
    case SE_X87_SUBR: *out = extF80_sub(b, a); break;
    case SE_X87_MUL:  *out = extF80_mul(a, b); break;
    case SE_X87_DIV:  *out = extF80_div(a, b); break;
    default:          *out = extF80_div(b, a); break;
    }
    uint32_t xf = se_x87_xflags();
    if (nanop) xf &= SE_X87_IE; /* NaN input: only IE (quieted sNaN) may be reported */
    return flags | xf;
}

/* FLZ/FSTZ/FSTP: memory loads/stores. FLD m32/m64 preserves sNaN bits (no quieting) and
 * raises DE for denormal sources, like the FPU. FLD m80 is a pure bit copy. */
static inline int se_x87_fld(SeCpu *c, uint64_t addr, unsigned size) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    extFloat80_t v; v.signif = 0; v.signExp = 0;
    uint32_t flags = 0;
    if (size == 4) {
        uint32_t b = (uint32_t)se_load(c, addr, 4); if (c->error) return c->error;
        uint32_t e = (b >> 23) & 0xff;
        if (e == 0xff && (b & 0x7fffff)) { /* NaN: map bits; sNaN sources are quietened with IE */
            v.signExp = (uint16_t)(0x7fff | ((b >> 31) << 15));
            v.signif = ((uint64_t)((b >> 30) & 1) << 62) | ((uint64_t)(b & 0x3fffff) << 40)
                       | UINT64_C(0xc000000000000000);
            if (!(b & 0x400000)) flags |= SE_X87_IE;
        } else {
            if (e == 0 && (b & 0x7fffff)) flags |= SE_X87_DE;
            v = f32_to_extF80((float32_t){ b });
        }
    } else if (size == 8) {
        uint64_t b = se_load(c, addr, 8); if (c->error) return c->error;
        uint32_t e = (uint32_t)(b >> 52) & 0x7ff;
        if (e == 0x7ff && (b & UINT64_C(0xfffffffffffff))) {
            v.signExp = (uint16_t)(0x7fff | ((b >> 63) << 15));
            v.signif = ((uint64_t)((b >> 51) & 1) << 62) | ((b & UINT64_C(0x7ffffffffffff)) << 11)
                       | UINT64_C(0xc000000000000000);
            if (!(b & UINT64_C(0x8000000000000))) flags |= SE_X87_IE;
        } else {
            if (e == 0 && (b & UINT64_C(0xfffffffffffff))) flags |= SE_X87_DE;
            v = f64_to_extF80((float64_t){ b });
        }
    } else {
        uint64_t lo = se_load(c, addr, 8), hi = se_load(c, addr + 8, 2); if (c->error) return c->error;
        memcpy(&v.signif, &lo, 8); v.signExp = (uint16_t)hi;
    }
    if (se_x87_commit(c, s, flags)) return c->error;
    return se_x87_push(c, s, &v);
}
static inline int se_x87_fld_r(SeCpu *c, unsigned i) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    /* reading an empty st(i) is a masked stack fault natively (IS+IE, indefinite pushed):
     * explicit stop in this profile */
    if (se_x87_req(c, s, (top + i) & 7)) return c->error;
    extFloat80_t v = s->r[(top + i) & 7];
    return se_x87_push(c, s, &v);
}
/* RC-exact raw (sign,exp,sig) -> m32/m64 store conversion matching the Pentium+
 * FST/FSTP datapath, adjudicated against native x86-64 fld m80 + fstp m32/m64
 * over every register class x RC x corner (agent workspace probes fstp_raw2.c /
 * fstp_corner.c, >32k states):
 *  - pseudo-infinity / pseudo-NaN (exp 0x7fff, J bit clear) and unnormal incl.
 *    pseudo-zero (0<exp<0x7fff, J clear) store the QNaN indefinite, IE only
 *    (native: no PE even when the raw conversion would be inexact);
 *  - NaN registers (J set) store the quieted payload, truncated, never rounded:
 *    m32 keeps sig bits 61..40 + forced quiet bit 22, m64 keeps sig bits 62..11
 *    with bit 51 forced (native: sNaN 8000000000000800:7fff -> 7ff8000000000001);
 *    IE only for sNaN sources, none for QNaN;
 *  - infinity: +-inf; exp==0 sig==0: +-0 (both flag-free);
 *  - denormal / pseudo-denormal registers (exp 0, sig!=0) convert exactly like
 *    the value sig*2^-16446 - softfloat's extF80_to_f32/f64 cannot be used
 *    here: subnormal 80-bit sources go down roundPack's int_fast16_t exp path
 *    and produce garbage (observed +-inf/+-max on LP64 hosts);
 *  - normal registers: IEEE round to the destination per RC (x87 RC bits 10..11:
 *    0=nearest-even, 1=down, 2=up, 3=truncate); masked overflow stores +-inf for
 *    nearest/up(toward sign)/down(away from sign) and +-max otherwise, OE|PE
 *    always; underflow is detected BEFORE rounding (x86 tininess): any inexact
 *    value below the smallest normal raises UE|PE (native: value just below
 *    2^-126 rounding up to the minimum normal still sets UE); exact subnormal
 *    stores raise nothing; PE whenever inexact. C1 (round direction) is not
 *    modeled (harness masks it). */
static inline int se_x87_nbits(uint64_t x) { int n = 0; while (!(x >> 63)) { x <<= 1; ++n; } return n; }
static inline uint64_t se_x87_fst_conv(uint16_t cw, uint64_t sg, uint16_t sexp, unsigned size,
                                       uint32_t *fl) {
    unsigned sign = sexp >> 15, e = sexp & 0x7fff, rc = (cw >> 10) & 3;
    unsigned fb = size == 4 ? 23u : 52u;              /* fraction field width */
    unsigned p = size == 4 ? 24u : 53u;               /* precision incl. hidden bit */
    int En = size == 4 ? -126 : -1022, Emin = size == 4 ? -149 : -1074, Emax = size == 4 ? 127 : 1023;
    uint64_t sgn = (uint64_t)sign << (size == 4 ? 31 : 63);
    *fl = 0;
    if (e == 0x7fff) {
        if (!(sg >> 63)) { /* pseudo-infinity / pseudo-NaN: unsupported, indefinite
                           * (sign-independent, native-evidenced) */
            *fl = SE_X87_IE;
            return size == 4 ? UINT64_C(0xffc00000) : UINT64_C(0xfff8000000000000);
        }
        if (!(sg & UINT64_C(0x7fffffffffffffff)))    /* infinity */
            return sgn | (size == 4 ? UINT64_C(0x7f800000) : UINT64_C(0x7ff0000000000000));
        if (!(sg & UINT64_C(0x4000000000000000))) *fl = SE_X87_IE; /* sNaN source */
        return sgn | (size == 4 ? UINT64_C(0x7fc00000) | ((sg >> 40) & UINT64_C(0x3fffff))
                                : UINT64_C(0x7ff8000000000000)
                                  | ((sg >> 11) & UINT64_C(0x7ffffffffffff)));
    }
    if (e != 0 && !(sg >> 63)) { /* unnormal / pseudo-zero: unsupported, indefinite */
        *fl = SE_X87_IE;
        return (size == 4 ? UINT64_C(0xffc00000) : UINT64_C(0xfff8000000000000));
    }
    if (sg == 0) return sgn;                          /* +-0 (exp 0, sig 0) */
    /* value = sg * 2^(E-16446), E = e ? e : 1: normal (J counted);
     * denormal/pseudo-denormal (exp==0) keep the integer bit unscaled */
    int E = e ? (int)e : 1;
    int lz = se_x87_nbits(sg);                        /* leading zeros */
    int ev = E - 16446 + (63 - lz);              /* value = 1.f * 2^ev */
    if (ev >= En) {                                   /* normal result range */
        int drop = (63 - lz) - (int)(p - 1);
        uint64_t keep, rest;
        if (drop > 0) { keep = sg >> drop; rest = sg & ((UINT64_C(1) << drop) - 1); }
        else { keep = sg << -drop; rest = 0; }
        unsigned inc = 0;
        if (rest) {
            if (rc == 0) { uint64_t half = UINT64_C(1) << (drop - 1);
                           inc = rest > half || (rest == half && (keep & 1)); }
            else if (rc == 1) inc = sign;             /* toward -inf */
            else if (rc == 2) inc = !sign;            /* toward +inf */
        }
        keep += inc;
        if (keep >> p) { keep >>= 1; ++ev; }
        if (ev > Emax) {                              /* masked overflow: OE|PE always */
            *fl = SE_X87_OE | SE_X87_PE;
            int inf = rc == 0 ? 1 : rc == 3 ? 0 : rc == 1 ? (int)sign : (int)!sign;
            return sgn | (inf ? (size == 4 ? UINT64_C(0x7f800000) : UINT64_C(0x7ff0000000000000))
                              : (size == 4 ? UINT64_C(0x7f7fffff) : UINT64_C(0x7fefffffffffffff)));
        }
        if (rest) *fl = SE_X87_PE;
        return sgn | ((uint64_t)(unsigned)(ev + (size == 4 ? 127 : 1023)) << fb)
               | (keep & ((UINT64_C(1) << fb) - 1));
    }
    /* subnormal/zero result: round at the denormal scale 2^Emin */
    int r = Emin - (E - 16446);                  /* value = sg / 2^r, r >= 1 */
    uint64_t keep, rest;
    if (r >= 64) { keep = 0; rest = sg; }
    else { keep = sg >> r; rest = sg & ((UINT64_C(1) << r) - 1); }
    unsigned inc = 0;
    if (rest) {
        *fl = SE_X87_UE | SE_X87_PE;                  /* tiny (before rounding) + inexact */
        if (r >= 64) inc = rc == 1 ? sign : rc == 2 ? !sign : 0;
        else {
            uint64_t half = UINT64_C(1) << (r - 1);
            if (rc == 0) inc = rest > half || (rest == half && (keep & 1));
            else if (rc == 1) inc = sign;
            else if (rc == 2) inc = !sign;
        }
    }
    keep += inc;                                      /* may reach 2^(p-1): minimum normal */
    unsigned ef = (keep >> (p - 1)) ? 1u : 0u;
    return sgn | ((uint64_t)ef << fb) | (keep & ((UINT64_C(1) << fb) - 1));
}

/* FST/FSTP to memory. m80 stores register bits verbatim; m32/m64 round per RC
 * through the raw converter above. */
static inline int se_x87_fst(SeCpu *c, uint64_t addr, unsigned size, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    extFloat80_t raw = s->r[top];
    if (size == 10) { /* m80 stores the register bits verbatim, no normalization */
        uint64_t lo; memcpy(&lo, &raw.signif, 8);
        se_store(c, addr, lo, 8); se_store(c, addr + 8, raw.signExp, 2);
        if (c->error) return c->error;
        return pop ? se_x87_pop(c, s) : SE_OK;
    }
    uint32_t fl;
    uint64_t bits = se_x87_fst_conv(s->cw, raw.signif, raw.signExp, size, &fl);
    if (se_x87_commit(c, s, fl)) return c->error;
    se_store(c, addr, bits, size);
    if (c->error) return c->error;
    return pop ? se_x87_pop(c, s) : SE_OK;
}
static inline int se_x87_fst_r(SeCpu *c, unsigned i, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    s->r[(top + i) & 7] = s->r[top]; se_x87_valid(s, (top + i) & 7);
    return pop ? se_x87_pop(c, s) : SE_OK;
}

/* m32/m64 real memory operand class: sNaN raises IE, denormal raises DE (same as the
 * FLD forms; the conversion itself discards softfloat flags, so classify raw bits). */
static inline uint32_t se_x87_memclass(uint64_t bits, unsigned size) {
    uint32_t e = size == 4 ? (uint32_t)(bits >> 23) & 0xffu : (uint32_t)(bits >> 52) & 0x7ffu;
    uint64_t frac = size == 4 ? bits & 0x7fffffu : bits & UINT64_C(0xfffffffffffff);
    if (e == (size == 4 ? 0xffu : 0x7ffu)) {
        uint64_t quiet = size == 4 ? 0x400000u : UINT64_C(0x8000000000000);
        return (frac && !(bits & quiet)) ? SE_X87_IE : 0; /* sNaN: IE (value is quieted by the op) */
    }
    return (e == 0 && frac) ? SE_X87_DE : 0;
}
/* m32/m64 -> register conversion for memory operands. NaN encodings are mapped by
 * hand (integer bit + quiet bit + payload): the vendored softfloat's
 * f32_to_extF80/f64_to_extF80 return non-NaN garbage for NaN inputs
 * (native-adjudicated, probe/cls_repro.c); everything else goes through softfloat. */
static inline extFloat80_t se_x87_memreg(uint64_t raw, unsigned size) {
    extFloat80_t v;
    if (size == 4) {
        uint32_t e = (uint32_t)(raw >> 23) & 0xffu;
        if (e == 0xffu && (raw & 0x7fffffu)) {
            v.signExp = (uint16_t)(0x7fffu | ((raw >> 31) << 15));
            v.signif = UINT64_C(0xc000000000000000) | ((raw & 0x3fffffu) << 40);
            return v;
        }
        float32_t f = { (uint32_t)raw }; return f32_to_extF80(f);
    }
    uint32_t e = (uint32_t)(raw >> 52) & 0x7ffu;
    if (e == 0x7ffu && (raw & UINT64_C(0xfffffffffffff))) {
        v.signExp = (uint16_t)(0x7fffu | ((raw >> 63) << 15));
        v.signif = UINT64_C(0xc000000000000000) | ((raw & UINT64_C(0x7ffffffffffff)) << 11);
        return v;
    }
    float64_t d = { raw }; return f64_to_extF80(d);
}
/* FADD/FSUB/FSUBR/FMUL/FDIV/FDIVR with memory (m32/m64) source into st(0). */
static inline int se_x87_farith(SeCpu *c, unsigned op, uint64_t addr, unsigned size) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    extFloat80_t b; b.signif = 0; b.signExp = 0;
    uint32_t mfl;
    if (size == 4) { uint32_t raw = (uint32_t)se_load(c, addr, 4); if (c->error) return c->error;
        mfl = se_x87_memclass(raw, 4); b = se_x87_memreg(raw, 4); }
    else { uint64_t raw = se_load(c, addr, 8); if (c->error) return c->error;
        mfl = se_x87_memclass(raw, 8); b = se_x87_memreg(raw, 8); }
    se_x87_set_pc(s->cw);
    extFloat80_t out;
    uint32_t flags = se_x87_arith(s, op, s->r[top], b, &out) | mfl;
    if (se_x87_commit(c, s, flags)) return c->error;
    s->r[top] = out;
    return SE_OK;
}
/* Register forms (incl. faddp/fsubp/... with pop): dst = dst OP src in Intel order. */
static inline int se_x87_farith_r(SeCpu *c, unsigned op, unsigned dst, unsigned src, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, (top + dst) & 7) || se_x87_req(c, s, (top + src) & 7)) return c->error;
    se_x87_set_pc(s->cw);
    extFloat80_t out;
    uint32_t flags = se_x87_arith(s, op, s->r[(top + dst) & 7], s->r[(top + src) & 7], &out);
    if (se_x87_commit(c, s, flags)) return c->error;
    s->r[(top + dst) & 7] = out; se_x87_valid(s, (top + dst) & 7);
    if (pop && se_x87_pop(c, s)) return c->error;
    return SE_OK;
}
/* FIADD/FIMUL/FISUB/FISUBR/FIDIV/FIDIVR: m16/m32 integer source. */
static inline int se_x87_fiop(SeCpu *c, unsigned op, uint64_t addr, unsigned size) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    int64_t iv = size == 2 ? (int16_t)se_load(c, addr, 2) : (int32_t)se_load(c, addr, 4);
    if (c->error) return c->error;
    se_x87_set_pc(s->cw);
    extFloat80_t out;
    uint32_t flags = se_x87_arith(s, op, s->r[top], i64_to_extF80(iv), &out);
    if (se_x87_commit(c, s, flags)) return c->error;
    s->r[top] = out;
    return SE_OK;
}
/* FILD m16/m32/m64. */
static inline int se_x87_fild(SeCpu *c, uint64_t addr, unsigned size) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    int64_t iv = size == 2 ? (int16_t)se_load(c, addr, 2) : size == 4 ? (int32_t)se_load(c, addr, 4)
                                                                       : (int64_t)se_load(c, addr, 8);
    if (c->error) return c->error;
    extFloat80_t v = i64_to_extF80(iv);
    return se_x87_push(c, s, &v);
}
/* FIST/FISTP (round per RC) and FISTTP (truncate). NaN/overflow stores the integer
 * indefinite for the destination width (softfloat 8086-SSE already returns INTxx_MIN
 * for NaN/overflow with IE; m16 range-checks after the i32 conversion). */
static inline int se_x87_fist(SeCpu *c, uint64_t addr, unsigned size, int pop, int truncate) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    extFloat80_t vv = s->r[top];
    int bad;
    uint32_t flags = se_x87_prep(&vv, &bad) & (uint32_t)~SE_X87_DE; /* FIST never raises DE */
    uint8_t rm = truncate ? softfloat_round_minMag : se_x87_sf_round(s->cw);
    softfloat_roundingMode = rm; softfloat_exceptionFlags = 0;
    uint32_t fl;
    if (size == 2 || size == 4) {
        int32_t iv = bad ? INT32_MIN : extF80_to_i32(vv, rm, 1);
        fl = flags | se_x87_xflags() | (bad ? SE_X87_IE : 0);
        if (size == 2 && (iv < -32768 || iv > 32767)) { fl |= SE_X87_IE; iv = INT16_MIN; }
        if (se_x87_commit(c, s, fl)) return c->error;
        se_store(c, addr, size == 2 ? (uint64_t)(uint16_t)(int16_t)iv : (uint64_t)(uint32_t)iv, size);
    } else {
        int64_t iv = bad ? INT64_MIN : extF80_to_i64(vv, rm, 1);
        fl = flags | se_x87_xflags() | (bad ? SE_X87_IE : 0);
        if (se_x87_commit(c, s, fl)) return c->error;
        se_store(c, addr, (uint64_t)iv, 8);
    }
    if (c->error) return c->error;
    return pop ? se_x87_pop(c, s) : SE_OK;
}

/* Ordered magnitude compare on raw encoding: value = sig * 2^(E-16446) with
 * E = exp ? exp : 1 (exp==0 keeps the explicit integer bit unscaled, the Intel
 * 0.f convention; softfloat's extF80_lt/eq disagree with native x86 for
 * pseudo-denormal / tiny-normal pairs, so compare raw integers).
 * Returns -1 (|a|<|b|), 0 (equal), 1 (|a|>|b|). */
static inline int se_x87_mag_cmp(uint64_t sa, uint16_t ea, uint64_t sb, uint16_t eb) {
    int Ea = (ea & 0x7fff) ? (int)(ea & 0x7fff) : 1;
    int Eb = (eb & 0x7fff) ? (int)(eb & 0x7fff) : 1;
    if (!sa) return sb ? -1 : 0;
    if (!sb) return 1;
    if (Ea == Eb) return sa < sb ? -1 : sa > sb;
    if (Ea > Eb) {
        int sh = Ea - Eb;
        if (sh >= 64) return 1;
        unsigned __int128 l = (unsigned __int128)sa << sh;
        return l < (unsigned __int128)sb ? -1 : 1;
    }
    int sh = Eb - Ea;
    if (sh >= 64) return -1;
    unsigned __int128 r = (unsigned __int128)sb << sh;
    return (unsigned __int128)sa < r ? -1 : 1;
}

/* FCOM core: C0 (st<src), C2 (unordered), C3 (equal); IE on any sNaN or unsupported
 * encoding; DE on denormal operands. QNaN operands compare unordered without IE. */
static inline int se_x87_compare(SeCpu *c, extFloat80_t a, extFloat80_t b, int pop,
                                 uint32_t extra) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (pop && se_x87_req(c, s, top)) return c->error; /* pop target must be non-empty */
    int bada, badb;
    uint32_t flags = se_x87_prep(&a, &bada) | se_x87_prep(&b, &badb) | extra;
    unsigned c0, c2 = 0, c3;
    if (bada || badb || se_x87_is_nan(&a) || se_x87_is_nan(&b)) {
        c0 = c2 = c3 = 1;
        /* FCOM/FCOMP raise IE on ANY NaN operand (8087 rule, native-verified);
         * FUCOM* forms are not lifted through this path */
        flags |= SE_X87_IE;
    } else if (a.signif == 0 && b.signif == 0) {
        c0 = c3 = 1; /* +-0 == +-0 */
    } else {
        unsigned sga = a.signExp >> 15, sgb = b.signExp >> 15;
        if (sga != sgb) { c0 = sga; c3 = 0; }
        else {
            int m = se_x87_mag_cmp(a.signif, a.signExp, b.signif, b.signExp);
            c0 = (unsigned)(sga ? m > 0 : m < 0);
            c3 = (unsigned)(m == 0);
        }
    }
    if (se_x87_commit(c, s, flags)) return c->error;
    s->sw = (uint16_t)((s->sw & ~0x4500u) | (c0 << 8) | (c2 << 10) | (c3 << 14));
    return pop ? se_x87_pop(c, s) : SE_OK;
}
static inline int se_x87_fcom(SeCpu *c, uint64_t addr, unsigned size, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    extFloat80_t b;
    uint32_t mfl;
    if (size == 4) { uint32_t raw = (uint32_t)se_load(c, addr, 4); if (c->error) return c->error;
        mfl = se_x87_memclass(raw, 4); b = se_x87_memreg(raw, 4); }
    else { uint64_t raw = se_load(c, addr, 8); if (c->error) return c->error;
        mfl = se_x87_memclass(raw, 8); b = se_x87_memreg(raw, 8); }
    if (mfl & ~(uint32_t)s->cw & 0x3fu) return c->error = SE_TARGET; /* unmasked: stop */
    /* mfl (sNaN IE / denormal DE of the source) joins the compare flags BEFORE the
     * commit so the x87 priority rule applies (IE suppresses DE natively). */
    return se_x87_compare(c, s->r[top], b, pop, mfl);
}
static inline int se_x87_fcom_r(SeCpu *c, unsigned i, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top) || se_x87_req(c, s, (top + i) & 7)) return c->error;
    return se_x87_compare(c, s->r[top], s->r[(top + i) & 7], pop, 0);
}
static inline int se_x87_ficom(SeCpu *c, uint64_t addr, unsigned size, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    int64_t iv = size == 2 ? (int16_t)se_load(c, addr, 2) : (int32_t)se_load(c, addr, 4);
    if (c->error) return c->error;
    return se_x87_compare(c, s->r[top], i64_to_extF80(iv), pop, 0);
}
/* FCOMI/FCOMIP: ZF/PF/CF from C3/C2/C0; the x87 status word C bits stay unchanged. */
static inline int se_x87_fcomi(SeCpu *c, unsigned i, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top) || se_x87_req(c, s, (top + i) & 7)) return c->error;
    extFloat80_t a = s->r[top], b = s->r[(top + i) & 7];
    int bada, badb;
    uint32_t flags = se_x87_prep(&a, &bada) | se_x87_prep(&b, &badb);
    unsigned cf, pf, zf;
    if (bada || badb || se_x87_is_nan(&a) || se_x87_is_nan(&b)) {
        cf = pf = zf = 1;
        /* FCOMI/FCOMIP raise IE on ANY NaN operand (native-verified) */
        flags |= SE_X87_IE;
    } else if (a.signif == 0 && b.signif == 0) {
        cf = 0; zf = 1; pf = 0; /* +-0 == +-0 */
    } else {
        unsigned sga = a.signExp >> 15, sgb = b.signExp >> 15; /* raw compare (above) */
        if (sga != sgb) { cf = sga; zf = 0; }
        else {
            int m = se_x87_mag_cmp(a.signif, a.signExp, b.signif, b.signExp);
            cf = (unsigned)(sga ? m > 0 : m < 0);
            zf = (unsigned)(m == 0);
        }
        pf = 0;
    }
    if (se_x87_commit(c, s, flags)) return c->error;
    c->flags = (c->flags & ~((uint64_t)(CF | PF | ZF))) | (cf ? CF : 0) | (pf ? PF : 0) | (zf ? ZF : 0);
    c->defined_flags |= CF | PF | ZF;
    return pop ? se_x87_pop(c, s) : SE_OK;
}
/* FCMOVcc st, st(i): cond 1=b 2=be 3=e 4=nb 5=nbe 6=ne 7=pu 8=np. */
static inline int se_x87_fcmov(SeCpu *c, unsigned cond, unsigned i) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top) || se_x87_req(c, s, (top + i) & 7)) return c->error;
    int cf = (c->flags & CF) != 0, zf = (c->flags & ZF) != 0, pf = (c->flags & PF) != 0;
    int take = cond == 1 ? cf : cond == 2 ? (cf || zf) : cond == 3 ? zf : cond == 4 ? !cf
               : cond == 5 ? !(cf || zf) : cond == 6 ? !zf : cond == 7 ? pf : !pf;
    if (take) { s->r[top] = s->r[(top + i) & 7]; se_x87_valid(s, top); }
    return SE_OK;
}
static inline int se_x87_fnstsw(SeCpu *c, uint64_t addr, int to_ax) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    uint64_t v = s->sw;
    if (to_ax) se_put(c, 0, 16, 0, v);
    else se_store(c, addr, v, 2);
    return c->error;
}
static inline int se_x87_fnstcw(SeCpu *c, uint64_t addr) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    se_store(c, addr, s->cw, 2);
    return c->error;
}
/* FRNDINT: round st(0) per RC; DE on denormal source; unsupported encodings become
 * QNaN indefinite with IE. */
static inline int se_x87_frndint(SeCpu *c) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    int bad;
    extFloat80_t vv = s->r[top];
    uint32_t flags = se_x87_prep(&vv, &bad);
    extFloat80_t out;
    if (bad) { out = se_x87_indef(); flags |= SE_X87_IE; }
    else {
        softfloat_roundingMode = se_x87_sf_round(s->cw); softfloat_exceptionFlags = 0;
        out = extF80_roundToInt(vv, softfloat_roundingMode, 1);
        flags |= se_x87_xflags();
    }
    if (se_x87_commit(c, s, flags)) return c->error;
    s->r[top] = out;
    return SE_OK;
}
static inline int se_x87_ffree(SeCpu *c, unsigned i, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    s->tw |= (uint16_t)(3u << (((top + i) & 7) * 2));
    if (pop) { /* FFREEP: free is unconditional, the pop never faults on the
                * freshly emptied st(0) (se_x87_pop would stop on it) */
        s->sw = (uint16_t)((s->sw & ~0x3800u) | (((top + 1) & 7) << 11));
    }
    return SE_OK;
}
/* FBSTP m80: packed BCD rounded per RC; packed BCD indefinite (0xFFFFC000000000000000)
 * on NaN/overflow/unsupported encodings. */
static inline int se_x87_fbstp(SeCpu *c, uint64_t addr, int pop) {
    SeX87State *s = se_x87(c); if (!s) return c->error;
    unsigned top = (s->sw >> 11) & 7;
    if (se_x87_req(c, s, top)) return c->error;
    extFloat80_t vv = s->r[top];
    int bad;
    uint32_t flags = se_x87_prep(&vv, &bad) & (uint32_t)~SE_X87_DE; /* FBSTP never raises DE */
    uint8_t bcd[10];
    uint8_t rm = se_x87_sf_round(s->cw);
    softfloat_roundingMode = rm; softfloat_exceptionFlags = 0;
    int64_t iv = bad ? INT64_MIN : extF80_to_i64(vv, rm, 1);
    uint32_t fl = flags | se_x87_xflags() | (bad ? SE_X87_IE : 0);
    if ((fl & SE_X87_IE) || iv > 999999999999999999ll || iv < -999999999999999999ll) {
        fl |= SE_X87_IE;
        if (se_x87_commit(c, s, fl)) return c->error;
        memset(bcd, 0, 10); bcd[7] = 0xc0; bcd[8] = 0xff; bcd[9] = 0xff; /* indefinite */
    } else {
        if (se_x87_commit(c, s, fl)) return c->error;
        uint64_t m = iv < 0 ? (uint64_t)(-(iv + 1)) + 1 : (uint64_t)iv;
        memset(bcd, 0, 10);
        for (unsigned k = 0; k < 9; ++k) { uint8_t d = (uint8_t)(m % 10); m /= 10; bcd[k] = (uint8_t)(d | (uint8_t)((m % 10) << 4)); m /= 10; }
        bcd[9] = (uint8_t)(iv < 0 ? 0x80 : 0);
    }
    uint64_t lo; memcpy(&lo, bcd, 8);
    se_store(c, addr, lo, 8); se_store(c, addr + 8, bcd[8] | (uint16_t)((uint16_t)bcd[9] << 8), 2);
    if (c->error) return c->error;
    return pop ? se_x87_pop(c, s) : SE_OK;
}
/* F2XM1: explicit stop. Matching the x87 transcendental bit-for-bit is not portable
 * (host long double is extF80 on x86-64 but fp128 on aarch64); a stop never fakes success. */
static inline int se_x87_f2xm1(SeCpu *c) {
    (void)se_x87(c);
    return c->error = SE_TARGET;
}
#endif
