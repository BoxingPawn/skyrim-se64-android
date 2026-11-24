/* Bounded SSE scalar bridge using vendored integer IEEE arithmetic.
 * The library's 8086-SSE specialization is required; native host FP state is
 * never modified. Thread-local SoftFloat state is reset from the guest for
 * every operation. Complete SSE/SEH, DAZ/FTZ and denormal delivery are open. */
#include "runtime.h"
#ifndef THREAD_LOCAL
#define THREAD_LOCAL _Thread_local
#endif
#include "softfloat.h"
#ifdef SE_FP_FTZ_EDGE_STATS
unsigned long se_fp_ftz_edge_hits;
#endif
static int se_fp_normal32(uint32_t x){x&=UINT32_C(0x7fffffff);return !x||(x>=UINT32_C(0x00800000)&&x<UINT32_C(0x7f800000));}
static int se_fp_normal64(uint64_t x){x&=UINT64_C(0x7fffffffffffffff);return !x||(x>=UINT64_C(0x0010000000000000)&&x<UINT64_C(0x7ff0000000000000));}
static int se_fp_denormal32(uint32_t x){return !(x&UINT32_C(0x7f800000))&&(x&UINT32_C(0x7fffff));}
static int se_fp_denormal64(uint64_t x){return !(x&UINT64_C(0x7ff0000000000000))&&(x&UINT64_C(0xfffffffffffff));}
static int se_fp_nan32(uint32_t x){return (x&UINT32_C(0x7f800000))==UINT32_C(0x7f800000)&&(x&UINT32_C(0x7fffff));}
static int se_fp_nan64(uint64_t x){return (x&UINT64_C(0x7ff0000000000000))==UINT64_C(0x7ff0000000000000)&&(x&UINT64_C(0xfffffffffffff));}
static int se_fp_arith_full(SeCpu*c,unsigned operation,uint64_t a,uint64_t b,uint64_t*out){
 static const uint_fast8_t rounds[]={softfloat_round_near_even,softfloat_round_min,softfloat_round_max,softfloat_round_minMag};
 softfloat_roundingMode=rounds[(c->mxcsr>>13)&3];softfloat_exceptionFlags=0;softfloat_detectTininess=softfloat_tininess_afterRounding;
 /* wide: operand width is64 (CVTSD2SS reads a double); unary ops ignore b. */
 int to_int=operation==SE_FP_F32_I32_TRUNC||operation==SE_FP_F32_I32_ROUND||operation==SE_FP_F32_I64_TRUNC||operation==SE_FP_F64_I32_TRUNC||operation==SE_FP_F64_I64_TRUNC,
  from_int=operation==SE_FP_I32_F32||operation==SE_FP_I64_F32||operation==SE_FP_I64_F64;
 int wide=operation==SE_FP_MUL64||operation==SE_FP_ADD64||operation==SE_FP_SUB64||operation==SE_FP_DIV64||operation==SE_FP_F64_F32||
  operation==SE_FP_F64_I32_TRUNC||operation==SE_FP_F64_I64_TRUNC,
  unary=operation==SE_FP_SQRT32||operation==SE_FP_F64_F32||operation==SE_FP_F32_F64||to_int||from_int;
 /* DAZ: denormal source operands become signed zero (no DE). Integer sources are exempt. */
 if((c->mxcsr&0x40)&&!from_int){
  if(wide){if(se_fp_denormal64(a))a&=UINT64_C(0x8000000000000000);if(!unary&&se_fp_denormal64(b))b&=UINT64_C(0x8000000000000000);}
  else{if(se_fp_denormal32((uint32_t)a))a&=UINT64_C(0x80000000);if(!unary&&se_fp_denormal32((uint32_t)b))b&=UINT64_C(0x80000000);}
 }
 uint64_t result=0;
 switch(operation){
 case SE_FP_MUL32:result=f32_mul((float32_t){(uint32_t)a},(float32_t){(uint32_t)b}).v;break;
 case SE_FP_ADD32:result=f32_add((float32_t){(uint32_t)a},(float32_t){(uint32_t)b}).v;break;
 case SE_FP_SUB32:result=f32_sub((float32_t){(uint32_t)a},(float32_t){(uint32_t)b}).v;break;
 case SE_FP_DIV32:result=f32_div((float32_t){(uint32_t)a},(float32_t){(uint32_t)b}).v;break;
 case SE_FP_SQRT32:result=f32_sqrt((float32_t){(uint32_t)a}).v;break;
 case SE_FP_MUL64:result=f64_mul((float64_t){a},(float64_t){b}).v;break;
 case SE_FP_ADD64:result=f64_add((float64_t){a},(float64_t){b}).v;break;
 case SE_FP_SUB64:result=f64_sub((float64_t){a},(float64_t){b}).v;break;
 case SE_FP_DIV64:result=f64_div((float64_t){a},(float64_t){b}).v;break;
 case SE_FP_F64_F32:result=f64_to_f32((float64_t){a}).v;break;
 case SE_FP_F32_F64:result=f32_to_f64((float32_t){(uint32_t)a}).v;break;
 /* Float->integer: NaN/overflow give the x86 integer indefinite (8086-SSE specialization) + IE. */
 case SE_FP_F32_I32_TRUNC:result=(uint32_t)f32_to_i32_r_minMag((float32_t){(uint32_t)a},1);break;
 case SE_FP_F32_I32_ROUND:result=(uint32_t)f32_to_i32((float32_t){(uint32_t)a},softfloat_roundingMode,1);break;
 case SE_FP_F32_I64_TRUNC:result=(uint64_t)f32_to_i64_r_minMag((float32_t){(uint32_t)a},1);break;
 case SE_FP_F64_I32_TRUNC:result=(uint32_t)f64_to_i32_r_minMag((float64_t){a},1);break;
 case SE_FP_F64_I64_TRUNC:result=(uint64_t)f64_to_i64_r_minMag((float64_t){a},1);break;
 case SE_FP_I32_F32:{uint32_t bits=(uint32_t)a;int32_t small;memcpy(&small,&bits,4);result=i32_to_f32(small).v;break;}
 case SE_FP_I64_F32:{int64_t big;memcpy(&big,&a,8);result=i64_to_f32(big).v;break;}
 case SE_FP_I64_F64:{int64_t big;memcpy(&big,&a,8);result=i64_to_f64(big).v;break;}
 default:return c->error=SE_TARGET;
 }
 uint_fast8_t flags=softfloat_exceptionFlags;
 /* FTZ with underflow masked: a denormal (tiny) result becomes signed zero, UE+PE. */
 if((c->mxcsr&0x8000)&&(c->mxcsr&0x800)&&!to_int){
  int out64=operation==SE_FP_MUL64||operation==SE_FP_ADD64||operation==SE_FP_SUB64||operation==SE_FP_DIV64||operation==SE_FP_F32_F64||operation==SE_FP_I64_F64;
  /* x86 (like the 8086-SSE specialization) judges tininess AFTER rounding to the destination precision
   * with unbounded exponent range: a result that is tiny in that sense but rounds UP to MIN_NORMAL when
   * denormalised (softfloat raises underflow, the bit pattern is a normal) is still flushed to signed
   * zero by FTZ, together with exact denormal results. A value that already rounds up to MIN_NORMAL at
   * full precision is not tiny and is not flushed (no UE either). */
#ifdef SE_FP_FTZ_EDGE_STATS
  /* Opt-in census of the only case whose result changed vs. the pre-fix helper: tiny (underflow raised)
   * but the rounded bit pattern is a normal (denormalisation rounded up to MIN_NORMAL). */
  if((flags&softfloat_flag_underflow)&&!(out64?se_fp_denormal64(result):se_fp_denormal32((uint32_t)result)))se_fp_ftz_edge_hits++;
#endif
  if((flags&softfloat_flag_underflow)||(out64?se_fp_denormal64(result):se_fp_denormal32((uint32_t)result))){result&=out64?UINT64_C(0x8000000000000000):UINT64_C(0x80000000);flags|=softfloat_flag_underflow|softfloat_flag_inexact;}
 }
 /* DE: a denormal operand is reported unless a NaN operand or invalid wins. */
 int denormal=(to_int||from_int)?0:wide?(se_fp_denormal64(a)||(!unary&&se_fp_denormal64(b))):(se_fp_denormal32((uint32_t)a)||(!unary&&se_fp_denormal32((uint32_t)b)));
 int nan=from_int?0:wide?(se_fp_nan64(a)||(!unary&&se_fp_nan64(b))):(se_fp_nan32((uint32_t)a)||(!unary&&se_fp_nan32((uint32_t)b)));
 uint32_t status=(flags&softfloat_flag_invalid?0x1:0)|(denormal&&!nan&&!(flags&(softfloat_flag_invalid|softfloat_flag_infinite))?0x2:0)|(flags&softfloat_flag_infinite?0x4:0)|
  (flags&softfloat_flag_overflow?0x8:0)|(flags&softfloat_flag_underflow?0x10:0)|(flags&softfloat_flag_inexact?0x20:0);
 /* With UM clear, x86 signals underflow for any nonzero tiny result,
  * including an EXACT subnormal. SoftFloat's IEEE masked-result status only
  * reports tiny AND inexact; do not silently accept the exact-tiny #XM case.
  * This remains an explicit pre-delivery stop (no destination/MXCSR commit). */
 if(!to_int&&!(c->mxcsr&0x800)){
  int out64=operation==SE_FP_MUL64||operation==SE_FP_ADD64||operation==SE_FP_SUB64||operation==SE_FP_DIV64||operation==SE_FP_F32_F64||operation==SE_FP_I64_F64;
  if(out64?se_fp_denormal64(result):se_fp_denormal32((uint32_t)result))status|=0x10;
 }
 /* #XM for any raised flag whose mask bit (flag<<7) is clear: stop, commit nothing. */
 if(status&~(c->mxcsr>>7)&0x3f)return c->error=SE_TRAP;
 c->mxcsr|=status;*out=result;return SE_OK;
}

#ifdef SE_FP_NATIVE_FAST
#include "fp_fast_core64.h"
/* OPT-IN native fast path (compile with -DSE_FP_NATIVE_FAST). Bit-exact to the
 * exact SoftFloat path below: taken only for MXCSR with reserved bits clear, all six
 * exceptions masked and round-to-nearest (DAZ/FTZ are irrelevant because no operand or
 * result is denormal), finite normal-or-zero inputs, and a finite normal-or-exact-zero
 * result. The only sticky flag such an operation can raise is PE; it is derived from
 * exact residuals (TwoSum for adds, exact double products, FMA remainders, exact int
 * round trips). Anything else returns 0 and takes the exact path. Host FP must be
 * default round-to-nearest (never altered by this runtime); build without fast-math
 * and (ARM clang) with -ffp-contract=off. */
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
int se_fp_native_fast_enabled=1;
#ifdef SE_FP_FAST_STATS
unsigned long se_fp_native_fast_hits;
#endif
/* Optional same-process A/B control: when SE64_FP_FAST_CONTROL names a file, its first
 * byte ('0' = exact path, anything else = fast path) is re-read every 65536 calls; the
 * environment variable SE64_FP_NATIVE_FAST=0 starts disabled. Racy by design (benign). */
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
static void se_fp_fast_poll(void){
 static int init;static const char*path;
 if(!init){init=1;path=getenv("SE64_FP_FAST_CONTROL");const char*e=getenv("SE64_FP_NATIVE_FAST");if(e&&e[0]=='0')se_fp_native_fast_enabled=0;}
 if(path){int fd=open(path,O_RDONLY|O_CLOEXEC);if(fd>=0){char ch;if(read(fd,&ch,1)==1)se_fp_native_fast_enabled=ch!='0';close(fd);}}
}
static int se_fp_fast(SeCpu*c,unsigned op,uint64_t a,uint64_t b,uint64_t*out){
 static unsigned polls;
 if(__builtin_expect(!(polls++&0xffffu),0))se_fp_fast_poll();
 if(!se_fp_native_fast_enabled)return 0;
 return se_fpc_try(c,op,a,b,out);
}
#endif
int se_fp_scalar(SeCpu*c,unsigned operation,uint64_t a,uint64_t b,uint64_t*out){
 if(c->error)return c->error;
#ifdef SE_FP_NATIVE_FAST
 if(se_fp_fast(c,operation,a,b,out))return SE_OK;
#endif
 if(c->mxcsr&UINT32_C(0xffff0000))return c->error=SE_TRAP;
 int all_masked=(c->mxcsr&0x1f80)==0x1f80&&!(c->mxcsr&0x8040); /* legacy profile: masked, no DAZ/FTZ */
 /* Full IEEE profile for basic arithmetic under masked exceptions without
  * DAZ/FTZ: softfloat's 8086-SSE specialization gives the x86 default results
  * (QNaN propagation/indefinite, infinities, denormals); sticky MXCSR flags are
  * IE/ZE/OE/UE/PE from softfloat and DE derived from denormal operands. Partially
  * unmasked MXCSR is admitted: only a raised unmasked flag stops (#XM). */
 if(operation==SE_FP_MUL32||operation==SE_FP_ADD32||operation==SE_FP_SUB32||operation==SE_FP_DIV32||operation==SE_FP_SQRT32||
    operation==SE_FP_MUL64||operation==SE_FP_ADD64||operation==SE_FP_SUB64||operation==SE_FP_DIV64||
    operation==SE_FP_F64_F32||operation==SE_FP_F32_F64||operation==SE_FP_F32_I32_TRUNC||operation==SE_FP_F32_I32_ROUND||
    operation==SE_FP_F32_I64_TRUNC||operation==SE_FP_F64_I32_TRUNC||operation==SE_FP_F64_I64_TRUNC||
    operation==SE_FP_I32_F32||operation==SE_FP_I64_F32||operation==SE_FP_I64_F64)
  return se_fp_arith_full(c,operation,a,b,out);
 if(!all_masked)return c->error=SE_TRAP; /* bounded legacy profile below assumes masked status */
 if(((operation==SE_FP_MUL32||operation==SE_FP_ADD32||operation==SE_FP_SUB32)&&(!se_fp_normal32((uint32_t)a)||!se_fp_normal32((uint32_t)b)))||
    (operation==SE_FP_DIV64&&(!se_fp_normal64(a)||!se_fp_normal64(b)||!(b&UINT64_C(0x7fffffffffffffff))))||
    (operation==SE_FP_DIV32&&(!se_fp_normal32((uint32_t)a)||!se_fp_normal32((uint32_t)b)||!(b&UINT64_C(0x7fffffff))))||
    ((operation==SE_FP_MUL64||operation==SE_FP_ADD64||operation==SE_FP_SUB64)&&(!se_fp_normal64(a)||!se_fp_normal64(b)))||
    ((operation==SE_FP_F32_F64||operation==SE_FP_F32_I32_TRUNC||operation==SE_FP_F32_I32_ROUND||operation==SE_FP_F32_I64_TRUNC||operation==SE_FP_SQRT32)&&!se_fp_normal32((uint32_t)a))||
    ((operation==SE_FP_F64_I64_TRUNC||operation==SE_FP_F64_I32_TRUNC||operation==SE_FP_F64_F32)&&!se_fp_normal64(a)))return c->error=SE_TRAP;
 if(operation==SE_FP_SQRT32&&(a&UINT64_C(0x80000000))&&(a&UINT64_C(0x7fffffff)))return c->error=SE_TRAP;
 static const uint_fast8_t rounds[]={softfloat_round_near_even,softfloat_round_min,softfloat_round_max,softfloat_round_minMag};
 softfloat_roundingMode=rounds[(c->mxcsr>>13)&3];softfloat_exceptionFlags=0;softfloat_detectTininess=softfloat_tininess_afterRounding;
 int64_t integer;memcpy(&integer,&a,8);uint64_t result=0;
 switch(operation){
 case SE_FP_I32_F32:{uint32_t bits=(uint32_t)a;int32_t small;memcpy(&small,&bits,4);result=i32_to_f32(small).v;break;}
 case SE_FP_I64_F32:result=i64_to_f32(integer).v;break;
 case SE_FP_I64_F64:result=i64_to_f64(integer).v;break;
 case SE_FP_SUB32:result=f32_sub((float32_t){(uint32_t)a},(float32_t){(uint32_t)b}).v;break;
 case SE_FP_ADD32:result=f32_add((float32_t){(uint32_t)a},(float32_t){(uint32_t)b}).v;break;
 case SE_FP_MUL32:result=f32_mul((float32_t){(uint32_t)a},(float32_t){(uint32_t)b}).v;break;
 case SE_FP_DIV64:result=f64_div((float64_t){a},(float64_t){b}).v;break;
 case SE_FP_F32_F64:result=f32_to_f64((float32_t){(uint32_t)a}).v;break;
 case SE_FP_F64_I64_TRUNC:result=(uint64_t)f64_to_i64_r_minMag((float64_t){a},1);break;
 case SE_FP_SQRT32:result=f32_sqrt((float32_t){(uint32_t)a}).v;break;
 case SE_FP_F32_I64_TRUNC:result=(uint64_t)f32_to_i64_r_minMag((float32_t){(uint32_t)a},1);break;
 case SE_FP_F32_I32_ROUND:result=(uint32_t)f32_to_i32((float32_t){(uint32_t)a},softfloat_roundingMode,1);break;
 case SE_FP_F32_I32_TRUNC:result=(uint32_t)f32_to_i32_r_minMag((float32_t){(uint32_t)a},1);break;
 case SE_FP_MUL64:result=f64_mul((float64_t){a},(float64_t){b}).v;break;
 case SE_FP_ADD64:result=f64_add((float64_t){a},(float64_t){b}).v;break;
 case SE_FP_SUB64:result=f64_sub((float64_t){a},(float64_t){b}).v;break;
 case SE_FP_DIV32:result=f32_div((float32_t){(uint32_t)a},(float32_t){(uint32_t)b}).v;break;
 case SE_FP_F64_F32:result=f64_to_f32((float64_t){a}).v;break;
 case SE_FP_F64_I32_TRUNC:result=(uint32_t)f64_to_i32_r_minMag((float64_t){a},1);break;
 default:return c->error=SE_TARGET;
 }
 uint_fast8_t flags=softfloat_exceptionFlags;
 if(((operation==SE_FP_MUL32||operation==SE_FP_ADD32||operation==SE_FP_SUB32)&&!se_fp_normal32((uint32_t)result))||
    ((operation==SE_FP_DIV64||operation==SE_FP_MUL64||operation==SE_FP_ADD64||operation==SE_FP_SUB64)&&!se_fp_normal64(result))||
    (operation==SE_FP_F64_F32&&!se_fp_normal32((uint32_t)result))||
    (operation==SE_FP_DIV32&&!se_fp_normal32((uint32_t)result))||
    (flags&(softfloat_flag_underflow|softfloat_flag_overflow|softfloat_flag_infinite)))return c->error=SE_TRAP;
 if(flags&~(softfloat_flag_inexact|softfloat_flag_invalid))return c->error=SE_TRAP;
 if((flags&softfloat_flag_invalid)&&operation!=SE_FP_F64_I64_TRUNC&&operation!=SE_FP_F64_I32_TRUNC&&operation!=SE_FP_F32_I32_TRUNC&&operation!=SE_FP_F32_I32_ROUND&&operation!=SE_FP_F32_I64_TRUNC)return c->error=SE_TRAP;
 c->mxcsr|=(flags&softfloat_flag_inexact?0x20:0)|(flags&softfloat_flag_invalid?1:0);
 *out=result;return SE_OK;
}

/* SQRTSD (see sqrt64_ext.h). */
int se_fp_sqrt64(SeCpu*c,uint64_t a,uint64_t*out){
 if(c->error)return c->error;
 if(c->mxcsr&UINT32_C(0xffff0000))return c->error=SE_TRAP;
 /* SQRTSD has the same DAZ/DE and masked-delivery rules as SQRTSS.
  * The square root of a nonzero binary64 value cannot be subnormal, so
  * FTZ has no output to flush. A negative subnormal becomes -0 under DAZ. */
 if((c->mxcsr&0x40)&&se_fp_denormal64(a))a&=UINT64_C(0x8000000000000000);
 static const uint_fast8_t rounds[]={softfloat_round_near_even,softfloat_round_min,softfloat_round_max,softfloat_round_minMag};
 softfloat_roundingMode=rounds[(c->mxcsr>>13)&3];softfloat_exceptionFlags=0;softfloat_detectTininess=softfloat_tininess_afterRounding;
 uint64_t result=f64_sqrt((float64_t){a}).v;uint_fast8_t flags=softfloat_exceptionFlags;
 uint32_t status=(flags&softfloat_flag_invalid?0x1:0)|(se_fp_denormal64(a)&&!se_fp_nan64(a)&&!(flags&softfloat_flag_invalid)?0x2:0)|(flags&softfloat_flag_inexact?0x20:0);
 if(status&~(c->mxcsr>>7)&0x3f)return c->error=SE_TRAP;
 c->mxcsr|=status;*out=result;return SE_OK;
}

/* x87 bodies (x87_64.h) call the extF80_* SoftFloat API directly from separate
 * shared objects that this driver (which links this object plus a softfloat
 * static archive) loads. Static archives drop unreferenced members, and the
 * scalar SSE bridge above does not reference any extF80_* routine, so without
 * forced references every x87-containing body would fail to load with an
 * undefined symbol. This external-linkage reference set pulls exactly the
 * archive members x87_64.h uses into every driver link site (HOST fp-host.o /
 * ARM64 fp-softfloat.o); the volatile stores keep the references alive at any
 * optimization level. Nothing needs to call it. */
void se_x87_softfloat_link(void);
void se_x87_softfloat_link(void) {
    /* softfloat.h hides the by-value extF80 API behind SOFTFLOAT_FAST_INT64
     * (the driver's softfloat archives are built with it). Only the function
     * addresses are referenced here; no call is made, so the extFloat80_t
     * layout in these declarations does not affect codegen - the symbols and
     * their archive members are what matters. */
    extern extFloat80_t extF80_add(extFloat80_t, extFloat80_t);
    extern extFloat80_t extF80_sub(extFloat80_t, extFloat80_t);
    extern extFloat80_t extF80_mul(extFloat80_t, extFloat80_t);
    extern extFloat80_t extF80_div(extFloat80_t, extFloat80_t);
    extern _Bool extF80_eq(extFloat80_t, extFloat80_t);
    extern _Bool extF80_lt(extFloat80_t, extFloat80_t);
    extern extFloat80_t extF80_roundToInt(extFloat80_t, uint_fast8_t, _Bool);
    extern float32_t extF80_to_f32(extFloat80_t);
    extern float64_t extF80_to_f64(extFloat80_t);
    extern int_fast32_t extF80_to_i32(extFloat80_t, uint_fast8_t, _Bool);
    extern int_fast64_t extF80_to_i64(extFloat80_t, uint_fast8_t, _Bool);
    extern extFloat80_t f32_to_extF80(float32_t);
    extern extFloat80_t f64_to_extF80(float64_t);
    extern extFloat80_t i64_to_extF80(int64_t);
    static void (*volatile refs[14])(void);
    unsigned i = 0;
    refs[i++] = (void (*)(void))extF80_add;
    refs[i++] = (void (*)(void))extF80_sub;
    refs[i++] = (void (*)(void))extF80_mul;
    refs[i++] = (void (*)(void))extF80_div;
    refs[i++] = (void (*)(void))extF80_eq;
    refs[i++] = (void (*)(void))extF80_lt;
    refs[i++] = (void (*)(void))extF80_roundToInt;
    refs[i++] = (void (*)(void))extF80_to_f32;
    refs[i++] = (void (*)(void))extF80_to_f64;
    refs[i++] = (void (*)(void))extF80_to_i32;
    refs[i++] = (void (*)(void))extF80_to_i64;
    refs[i++] = (void (*)(void))f32_to_extF80;
    refs[i++] = (void (*)(void))f64_to_extF80;
    refs[i++] = (void (*)(void))i64_to_extF80;
}
