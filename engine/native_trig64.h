/* Native-libm float adapters, not Windows UCRT bit/errno/FP parity.
 * RN/allmasked/noDAZFTZ normal/zero only. Sinf/Tanf/Cosf accept every finite
 * normal/zero angle with native-libm range reduction; subnormal angles are answered
 * exactly (sin/tan x, PE|UE; cos 1.0f, PE) without the native call. Native
 * precision maps to MXCSR sticky0x20; any other native errno/exception stops.
 * Save/restore entire native fenv+errno; no fabricated guest CRT errno.
 * Private volatile preservation convention; no Windows bit-equivalence claim. */
#ifndef SE64_NATIVE_TRIG64_H
#define SE64_NATIVE_TRIG64_H
#include "runtime.h"
#include <math.h>
#include <fenv.h>
#include <errno.h>
enum{SE_TRIG_TANF64,SE_TRIG_COSF64,SE_TRIG_SINF64};
static inline int se_native_trig_import64(SeCpu*c,unsigned operation){
 if(c->error)return c->error;
 if(operation>SE_TRIG_SINF64)return c->error=SE_TARGET;
 uint32_t bits=(uint32_t)se_lane(c->xmm[0],0,4),magnitude=bits&UINT32_C(0x7fffffff);
 if((c->mxcsr&~UINT32_C(0x3f))!=UINT32_C(0x1f80))return c->error=SE_TARGET;
 /* Signalling NaN remains an explicit stop before any guest state change. */
 if(magnitude>UINT32_C(0x7f800000)&&!(bits&UINT32_C(0x00400000)))return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 /* C99 Annex F: quiet NaN propagates payload/sign (no flags); +-inf -> qNaN + IE. */
 if(magnitude>UINT32_C(0x7f800000)){c->rip=ret;c->r[4]+=8;return SE_OK;}
 if(magnitude==UINT32_C(0x7f800000)){se_setlane(c->xmm[0],0,4,UINT32_C(0xffc00000));c->mxcsr|=0x01;c->rip=ret;c->r[4]+=8;return SE_OK;}
 /* Subnormal inputs (DAZ excluded above): sinf/tanf -> x (PE|UE), cosf -> 1.0f (PE). */
 if(magnitude&&magnitude<UINT32_C(0x800000)){
  if(operation==SE_TRIG_COSF64){se_setlane(c->xmm[0],0,4,UINT32_C(0x3f800000));c->mxcsr|=0x20;}
  else c->mxcsr|=0x30; /* xmm0 lane already holds x */
  c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 float input;memcpy(&input,&bits,4);int old_errno=errno;fenv_t saved;
 if(feholdexcept(&saved)){errno=old_errno;return c->error=SE_TARGET;}
 int environment_error=fesetenv(FE_DFL_ENV);
 if(!environment_error)environment_error=fesetround(FE_TONEAREST);
 int native_errno=0,raised=0;float result=0;
 if(!environment_error){errno=0;float(*volatile function)(float)=operation==SE_TRIG_TANF64?tanf:operation==SE_TRIG_COSF64?cosf:sinf;result=function(input);native_errno=errno;raised=fetestexcept(FE_ALL_EXCEPT);}
 int restore_error=fesetenv(&saved);errno=old_errno;
 uint32_t output;memcpy(&output,&result,4);
 if(environment_error||restore_error||native_errno||(raised&~FE_INEXACT)||(output&UINT32_C(0x7fffffff))>=UINT32_C(0x7f800000)||((output&UINT32_C(0x7fffffff))&&(output&UINT32_C(0x7fffffff))<UINT32_C(0x800000)))return c->error=SE_TARGET;
 uint32_t status=(raised&FE_INEXACT)?0x20:0;
 se_setlane(c->xmm[0],0,4,output);c->mxcsr|=status;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
