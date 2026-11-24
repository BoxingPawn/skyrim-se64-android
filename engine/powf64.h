/* Typed Win64 float powf adapter using genuine native libm, not a Windows
 * UCRT bit/errno/FP oracle. Explicit RN/allmasked/noDAZFTZ profile:
 * finite inputs including subnormals (negative bases require an integral
 * exponent), finite
 * normal/subnormal/zero output; overflow, divide-by-zero, invalid and NaN inputs stop.
 * Preserve private volatile/high-lane state, native errno/fenv and guest CRT
 * errno; propagate genuine INEXACT/UNDERFLOW. Native underflow ERANGE maps
 * declared guest Windows CRT_ERANGE34; a custom matherr on error stops. */
#ifndef SE64_POWF64_H
#define SE64_POWF64_H
#include "runtime.h"
#include <math.h>
#include <fenv.h>
#include <errno.h>
static inline int se_powf_int_parity(uint32_t raw){
 uint32_t mag=raw&UINT32_C(0x7fffffff);int e=(int)(mag>>23)-127;
 if(e<0)return 0;
 if(e>23)return 2;
 if(e==23)return (raw&1)?1:2;
 unsigned f=23u-(unsigned)e;uint32_t fmask=(UINT32_C(1)<<f)-1;
 if(raw&fmask)return 0;
 if(e==0)return 1;
 return ((raw>>f)&1)?1:2;
}
static inline int se_powf_import64(SeCpu*c,uint64_t guest_errno,uint64_t custom_matherr){
 if(c->error)return c->error;
 uint32_t bits=(uint32_t)se_lane(c->xmm[0],0,4),exponent=(uint32_t)se_lane(c->xmm[1],0,4);
 uint32_t magnitude=bits&UINT32_C(0x7fffffff),exp_mag=exponent&UINT32_C(0x7fffffff);
 unsigned s0=bits>>31,s1=exponent>>31;
 if((c->mxcsr&~UINT32_C(0x3f))!=UINT32_C(0x1f80))return c->error=SE_TARGET;
 if((magnitude>UINT32_C(0x7f800000)&&!(bits&UINT32_C(0x00400000)))||(exp_mag>UINT32_C(0x7f800000)&&!(exponent&UINT32_C(0x00400000))))return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!se_ptr(c,guest_errno,4,1))return c->error;
 /* C99 Annex F.9.4.4 quiet NaN and signed infinity rows (no errno/matherr). */
 if(magnitude>UINT32_C(0x7f800000)||exp_mag>UINT32_C(0x7f800000)){
  uint32_t out=(bits==UINT32_C(0x3f800000)||!exp_mag)?UINT32_C(0x3f800000):(magnitude>UINT32_C(0x7f800000)?bits:exponent);
  se_setlane(c->xmm[0],0,4,out);c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 if(magnitude==UINT32_C(0x7f800000)||exp_mag==UINT32_C(0x7f800000)){
  uint32_t out;
  if(!exp_mag)out=UINT32_C(0x3f800000);
  else if(exp_mag==UINT32_C(0x7f800000)){
   if(magnitude==UINT32_C(0x3f800000))out=UINT32_C(0x3f800000);
   else out=((magnitude>UINT32_C(0x3f800000))^(s1!=0))?UINT32_C(0x7f800000):0;
  }else{
   int odd=se_powf_int_parity(exponent)==1;
   uint32_t rs=(s0&&odd)?UINT32_C(0x80000000):0;
   out=s1?rs:(rs|UINT32_C(0x7f800000));
  }
  se_setlane(c->xmm[0],0,4,out);c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 if(!magnitude&&exp_mag&&s1){
  if(custom_matherr)return c->error=SE_TARGET;
  int odd=se_powf_int_parity(exponent)==1;
  uint32_t out=((s0&&odd)?UINT32_C(0x80000000):0)|UINT32_C(0x7f800000);
  se_store(c,guest_errno,34,4);if(c->error)return c->error;
  se_setlane(c->xmm[0],0,4,out);c->mxcsr|=0x04;c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 if(s0&&magnitude&&exp_mag&&se_powf_int_parity(exponent)==0){
  if(custom_matherr)return c->error=SE_TARGET;
  se_store(c,guest_errno,33,4);if(c->error)return c->error;
  se_setlane(c->xmm[0],0,4,UINT32_C(0xffc00000));c->mxcsr|=0x01;c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 float input,power;memcpy(&input,&bits,4);memcpy(&power,&exponent,4);int old_errno=errno;fenv_t saved;
 if(feholdexcept(&saved)){errno=old_errno;return c->error=SE_TARGET;}
 /* Native default environment explicitly clears host FTZ/DAZ as well. */
 int environment_error=fesetenv(FE_DFL_ENV);if(!environment_error)environment_error=fesetround(FE_TONEAREST);int native_errno=0,raised=0;float result=0;
 if(!environment_error){errno=0;float(*volatile function)(float,float)=powf;result=function(input,power);native_errno=errno;raised=fetestexcept(FE_ALL_EXCEPT);}
 int restore_error=fesetenv(&saved);errno=old_errno;
 uint32_t output;memcpy(&output,&result,4);
 uint32_t output_magnitude=output&UINT32_C(0x7fffffff);
 int overflow=(output_magnitude==UINT32_C(0x7f800000))&&!(raised&~(FE_INEXACT|FE_OVERFLOW));
 int underflow=(raised&FE_UNDERFLOW)||(magnitude&&output_magnitude<UINT32_C(0x800000));
 if(overflow&&!environment_error&&!restore_error&&(!native_errno||native_errno==ERANGE)){
  if(custom_matherr)return c->error=SE_TARGET;
  se_store(c,guest_errno,34,4);if(c->error)return c->error;
  se_setlane(c->xmm[0],0,4,output);c->mxcsr|=0x28;c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 if(environment_error||restore_error||(raised&~(FE_INEXACT|FE_UNDERFLOW))||output_magnitude>UINT32_C(0x7f7fffff)||(native_errno&&!(native_errno==ERANGE&&underflow)))return c->error=SE_TARGET;
 if(custom_matherr&&(native_errno||(raised&FE_UNDERFLOW)))return c->error=SE_TARGET;
 uint32_t status=((raised&FE_INEXACT)?0x20:0)|((raised&FE_UNDERFLOW)?0x10:0);
 /* UCRT reports ERANGE for an underflowing result; derive it from the FP status so the
  * result does not depend on the host libm errno policy (glibc: underflow to zero; bionic
  * leaves errno unset - found on the Tab S8 Ultra run, 2026-11-01). */
 if(native_errno==ERANGE||((raised&FE_UNDERFLOW)&&!output_magnitude))se_store(c,guest_errno,34,4);if(c->error)return c->error;
 se_setlane(c->xmm[0],0,4,output);c->mxcsr|=status;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
