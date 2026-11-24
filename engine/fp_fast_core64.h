/* Shared bit-exact native fast path for exact SSE scalar FP (FPFAST core).
 * Used by fp_softfloat.c (-DSE_FP_NATIVE_FAST, out-of-line helper) and by the opt-in
 * inline generator profile (fp_inline64.h, --fp-inline). Not part of runtime.h: default
 * runtime tokens stay identical. se_fpc_try() returns 1 and commits (*out, sticky PE)
 * only when the operation is inside the proven fast domain; returns 0 with NO state
 * change otherwise (the caller then runs the exact SoftFloat helper). Domain: MXCSR
 * reserved bits clear, all exceptions masked, RN; finite normal-or-zero inputs; finite
 * normal (or exact zero) results; F32 lowest-binade results excluded (x86 tininess is
 * judged before rounding). Host FP must be default RN, no fast-math; clang needs
 * -ffp-contract=off (pragma below, inside the function so it survives inlining). */
#ifndef SE64_FP_FAST_CORE64_H
#define SE64_FP_FAST_CORE64_H
#include "runtime.h"
#ifdef SE_FP_FAST_STATS
extern unsigned long se_fp_native_fast_hits;
#endif
static inline float se_ff32(uint32_t x){float f;memcpy(&f,&x,4);return f;}
static inline uint32_t se_fu32(float f){uint32_t x;memcpy(&x,&f,4);return x;}
static inline double se_ff64(uint64_t x){double f;memcpy(&f,&x,8);return f;}
static inline uint64_t se_fu64(double f){uint64_t x;memcpy(&x,&f,8);return x;}
static inline int se_fz32(uint32_t x){return !(x&UINT32_C(0x7fffffff));}
static inline int se_fz64(uint64_t x){return !(x&UINT64_C(0x7fffffffffffffff));}
/* normal-or-zero finite */
static inline int se_fn32(uint32_t x){uint32_t m=x&UINT32_C(0x7fffffff);return !m||(m-UINT32_C(0x00800000))<UINT32_C(0x7f000000);}
/* nonzero f32 results in the lowest binade may have been tiny BEFORE rounding (x86 tininess): exact path decides */
static inline int se_fr32(uint32_t x){uint32_t m=x&UINT32_C(0x7fffffff);return !m||m>=UINT32_C(0x01000000);}
static inline int se_fn64(uint64_t x){uint64_t m=x&UINT64_C(0x7fffffffffffffff);return !m||(m-UINT64_C(0x0010000000000000))<UINT64_C(0x7fe0000000000000);}
/* |x| in [2^-800, 2^800] (keeps FMA/TwoSum residuals representable) */
static inline int se_fband64(uint64_t x){uint64_t m=(x&UINT64_C(0x7fffffffffffffff))>>52;return m>=223&&m<=1823;}
static inline __attribute__((always_inline)) int se_fpc_try(SeCpu*c,unsigned op,uint64_t a,uint64_t b,uint64_t*out){
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
 if((c->mxcsr&UINT32_C(0xffff7f80))!=UINT32_C(0x1f80))return 0;
 uint64_t r;int inexact=0;
 switch(op){
 case SE_FP_ADD32:case SE_FP_SUB32:{
  uint32_t ua=(uint32_t)a,ub=(uint32_t)b;if(!se_fn32(ua)||!se_fn32(ub))return 0;
  if(op==SE_FP_SUB32)ub^=UINT32_C(0x80000000);
  float fa=se_ff32(ua),fb=se_ff32(ub),s=fa+fb;uint32_t us=se_fu32(s);if(!se_fn32(us))return 0;
  if(!se_fr32(us))return 0;
  float bb=s-fa,e=(fa-(s-bb))+(fb-bb);inexact=e!=0.0f;r=us;break;}
 case SE_FP_MUL32:{
  uint32_t ua=(uint32_t)a,ub=(uint32_t)b;if(!se_fn32(ua)||!se_fn32(ub))return 0;
  double d=(double)se_ff32(ua)*(double)se_ff32(ub);float f=(float)d;uint32_t uf=se_fu32(f);
  if(d==0.0){r=uf;break;} /* an operand is zero: exact signed zero */
  if(se_fz32(uf)||!se_fn32(uf)||!se_fr32(uf))return 0;
  inexact=(double)f!=d;r=uf;break;}
 case SE_FP_DIV32:{
  uint32_t ua=(uint32_t)a,ub=(uint32_t)b;if(!se_fn32(ua)||!se_fn32(ub)||se_fz32(ub))return 0;
  double da=(double)se_ff32(ua),db=(double)se_ff32(ub),d=da/db;float f=(float)d;uint32_t uf=se_fu32(f);
  if(da==0.0){r=uf;break;}
  if(se_fz32(uf)||!se_fn32(uf)||!se_fr32(uf))return 0;
  inexact=(double)f*db!=da;r=uf;break;}
 case SE_FP_SQRT32:{
  uint32_t ua=(uint32_t)a;if(!se_fn32(ua)||((ua&UINT32_C(0x80000000))&&!se_fz32(ua)))return 0;
  float f=__builtin_sqrtf(se_ff32(ua));uint32_t uf=se_fu32(f);
  inexact=(double)f*(double)f!=(double)se_ff32(ua);r=uf;break;}
 case SE_FP_ADD64:case SE_FP_SUB64:{
  uint64_t ub=op==SE_FP_SUB64?b^UINT64_C(0x8000000000000000):b;if(!se_fn64(a)||!se_fn64(ub))return 0;
  double fa=se_ff64(a),fb=se_ff64(ub),s=fa+fb;uint64_t us=se_fu64(s);if(!se_fn64(us))return 0;
  if(!se_fz64(us)&&!se_fband64(us))return 0; /* keep TwoSum residual far from overflow */
  double bb=s-fa,e=(fa-(s-bb))+(fb-bb);inexact=e!=0.0;r=us;break;}
 case SE_FP_MUL64:{
  if(!se_fn64(a)||!se_fn64(b))return 0;
  double fa=se_ff64(a),fb=se_ff64(b),p=fa*fb;uint64_t up=se_fu64(p);
  if(se_fz64(a)||se_fz64(b)){r=up;break;}
  if(!se_fband64(up))return 0;
  inexact=__builtin_fma(fa,fb,-p)!=0.0;r=up;break;}
 case SE_FP_DIV64:{
  if(!se_fn64(a)||!se_fn64(b)||se_fz64(b))return 0;
  double fa=se_ff64(a),fb=se_ff64(b),q=fa/fb;uint64_t uq=se_fu64(q);
  if(se_fz64(a)){r=uq;break;}
  if(!se_fband64(a)||!se_fband64(uq))return 0;
  inexact=__builtin_fma(-q,fb,fa)!=0.0;r=uq;break;}
 case SE_FP_F32_F64:{
  uint32_t ua=(uint32_t)a;if(!se_fn32(ua))return 0;
  r=se_fu64((double)se_ff32(ua));break;}
 case SE_FP_F64_F32:{
  if(!se_fn64(a))return 0;double d=se_ff64(a);float f=(float)d;uint32_t uf=se_fu32(f);
  if(d==0.0){r=uf;break;}
  if(se_fz32(uf)||!se_fn32(uf)||!se_fr32(uf))return 0;
  inexact=(double)f!=d;r=uf;break;}
 case SE_FP_I32_F32:{
  int32_t i=(int32_t)(uint32_t)a;float f=(float)i;inexact=(double)f!=(double)i;r=se_fu32(f);break;}
 case SE_FP_I64_F32:{
  int64_t i;memcpy(&i,&a,8);float f=(float)i;inexact=f>=9223372036854775808.0f||(int64_t)f!=i;r=se_fu32(f);break;}
 case SE_FP_I64_F64:{
  int64_t i;memcpy(&i,&a,8);double f=(double)i;inexact=f>=9223372036854775808.0||(int64_t)f!=i;r=se_fu64(f);break;}
 case SE_FP_F32_I32_TRUNC:{
  uint32_t ua=(uint32_t)a;if(!se_fn32(ua)||(ua&UINT32_C(0x7fffffff))>=UINT32_C(0x4f000000))return 0;
  float f=se_ff32(ua);int32_t t=(int32_t)f;inexact=(float)t!=f;r=(uint32_t)t;break;}
 case SE_FP_F32_I32_ROUND:{
  uint32_t ua=(uint32_t)a;if(!se_fn32(ua)||(ua&UINT32_C(0x7fffffff))>=UINT32_C(0x4f000000))return 0;
  float f=se_ff32(ua);int32_t t=(int32_t)f;float fr=f-(float)t;inexact=fr!=0.0f;
  if(fr>0.5f||(fr==0.5f&&(t&1)))++t;else if(fr<-0.5f||(fr==-0.5f&&(t&1)))--t;
  r=(uint32_t)t;break;}
 case SE_FP_F32_I64_TRUNC:{
  uint32_t ua=(uint32_t)a;if(!se_fn32(ua)||(ua&UINT32_C(0x7fffffff))>=UINT32_C(0x5f000000))return 0;
  float f=se_ff32(ua);int64_t t=(int64_t)f;inexact=(float)t!=f;r=(uint64_t)t;break;}
 case SE_FP_F64_I32_TRUNC:{
  if(!se_fn64(a)||(a&UINT64_C(0x7fffffffffffffff))>=UINT64_C(0x41e0000000000000))return 0;
  double f=se_ff64(a);int32_t t=(int32_t)f;inexact=(double)t!=f;r=(uint32_t)t;break;}
 case SE_FP_F64_I64_TRUNC:{
  if(!se_fn64(a)||(a&UINT64_C(0x7fffffffffffffff))>=UINT64_C(0x43e0000000000000))return 0;
  double f=se_ff64(a);int64_t t=(int64_t)f;inexact=(double)t!=f;r=(uint64_t)t;break;}
 default:return 0;
 }
 (void)b;
 if(inexact)c->mxcsr|=0x20;
#ifdef SE_FP_FAST_STATS
 ++se_fp_native_fast_hits;
#endif
 *out=r;return 1;
}
#endif
