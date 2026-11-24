/* Typed Win64 float logf using genuine platform libm, not a Windows UCRT
 * bit/errno/FP oracle. Positive finite input including subnormals, RN/allmasked/noDAZFTZ;
 * normal finite result except logf(+1)=+0. Only actual native INEXACT is
 * mapped to guest MXCSR. Guest CRT errno/LastError and private volatile/high
 * lanes are preserved; native errno/fenv are restored even on rejection. */
#ifndef SE64_LOGF64_H
#define SE64_LOGF64_H
#include "runtime.h"
#include <math.h>
#include <fenv.h>
#include <errno.h>
static inline int se_logf_import64(SeCpu*c){
 if(c->error)return c->error;
 uint32_t bits=(uint32_t)se_lane(c->xmm[0],0,4),mag=bits&UINT32_C(0x7fffffff);
 if((c->mxcsr&~UINT32_C(0x3f))!=UINT32_C(0x1f80))return c->error=SE_TARGET;
 if(mag>UINT32_C(0x7f800000)&&!(bits&UINT32_C(0x00400000)))return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(mag>UINT32_C(0x7f800000)){c->rip=ret;c->r[4]+=8;return SE_OK;}
 if(!mag){se_setlane(c->xmm[0],0,4,UINT32_C(0xff800000));c->mxcsr|=0x04;c->rip=ret;c->r[4]+=8;return SE_OK;}
 if(bits>>31){se_setlane(c->xmm[0],0,4,UINT32_C(0xffc00000));c->mxcsr|=0x01;c->rip=ret;c->r[4]+=8;return SE_OK;}
 if(bits==UINT32_C(0x7f800000)){c->rip=ret;c->r[4]+=8;return SE_OK;}
 float input;memcpy(&input,&bits,4);int old_errno=errno;fenv_t saved;
 if(feholdexcept(&saved)){errno=old_errno;return c->error=SE_TARGET;}
 /* Clear inherited native FTZ/DAZ, masks, rounding and sticky exceptions. */
 int environment_error=fesetenv(FE_DFL_ENV);if(!environment_error)environment_error=fesetround(FE_TONEAREST);
 int native_errno=0,raised=0;float result=0;
 if(!environment_error){errno=0;float(*volatile function)(float)=logf;result=function(input);native_errno=errno;raised=fetestexcept(FE_ALL_EXCEPT);}
 int restore_error=fesetenv(&saved);errno=old_errno;
 uint32_t output;memcpy(&output,&result,4);uint32_t magnitude=output&UINT32_C(0x7fffffff);
 if(environment_error||restore_error||native_errno||(raised&~FE_INEXACT)||magnitude>=UINT32_C(0x7f800000)||(magnitude&&magnitude<UINT32_C(0x800000))||(!magnitude&&(bits!=UINT32_C(0x3f800000)||output)))return c->error=SE_TARGET;
 se_setlane(c->xmm[0],0,4,output);c->mxcsr|=(raised&FE_INEXACT)?0x20:0;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
