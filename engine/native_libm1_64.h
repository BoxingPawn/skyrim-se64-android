/* Shared typed Win64 one-argument math-import adapter using the genuine
 * native (host/ARM) libm, NOT a Windows UCRT bit/errno oracle.
 * round21:se64-glm-crtmath
 * Declared profile, identical for every op below: guest MXCSR RN/all-masked/
 * no-DAZ/no-FTZ (sticky exception bits are input and are only OR-ed), input
 * binary32 or binary64 finite, plus atanf signed infinities only
 * (including subnormal inputs), mathematical per-op domain, result finite and
 * normal or one documented exact zero, native errno==0 and only FE_INEXACT
 * raised (mapped to guest MXCSR PE 0x20). Everything else is an explicit
 * SE_TARGET stop made BEFORE any guest state change; native errno/fenv are
 * saved and restored even on rejection. errno-setting UCRT paths (sqrt of a
 * negative, log of a non-positive, asin outside [-1,1], ...) are NOT modelled:
 * they stop. Upper XMM0 lanes and every other SeCpu field are preserved. */
#ifndef SE64_NATIVE_LIBM1_64_H
#define SE64_NATIVE_LIBM1_64_H
#include "runtime.h"
#include <math.h>
#include <fenv.h>
#include <errno.h>
enum{SE_L1_SQRT,SE_L1_SQRTF,SE_L1_CEIL,SE_L1_CEILF,SE_L1_FLOOR,SE_L1_EXP,SE_L1_EXPF,SE_L1_LOG,SE_L1_LOG2,SE_L1_SIN,SE_L1_COS,SE_L1_TAN,SE_L1_ASIN,SE_L1_ACOS,SE_L1_ATAN,SE_L1_SINF,SE_L1_ASINF,SE_L1_ACOSF,SE_L1_ATANF,SE_L1_LOG10F,SE_L1_COUNT};
static inline double(*se_libm1_pick64(unsigned op))(double){
 switch(op){case SE_L1_SQRT:return sqrt;case SE_L1_CEIL:return ceil;case SE_L1_FLOOR:return floor;case SE_L1_EXP:return exp;case SE_L1_LOG:return log;case SE_L1_LOG2:return log2;case SE_L1_SIN:return sin;case SE_L1_COS:return cos;case SE_L1_TAN:return tan;case SE_L1_ASIN:return asin;case SE_L1_ACOS:return acos;case SE_L1_ATAN:return atan;default:return 0;}
}
static inline float(*se_libm1_pick32(unsigned op))(float){
 switch(op){case SE_L1_SQRTF:return sqrtf;case SE_L1_CEILF:return ceilf;case SE_L1_EXPF:return expf;case SE_L1_SINF:return sinf;case SE_L1_ASINF:return asinf;case SE_L1_ACOSF:return acosf;case SE_L1_ATANF:return atanf;case SE_L1_LOG10F:return log10f;default:return 0;}
}
static inline int se_native_libm1_import64(SeCpu*c,unsigned op,unsigned width){
 if(c->error)return c->error;
 if(op>=SE_L1_COUNT||(width!=4&&width!=8))return c->error=SE_TARGET;
 if((c->mxcsr&~UINT32_C(0x3f))!=UINT32_C(0x1f80))return c->error=SE_TARGET;
 uint64_t raw=se_lane(c->xmm[0],0,width);
 uint64_t signbit=width==8?UINT64_C(0x8000000000000000):UINT64_C(0x80000000);
 uint64_t magnitude=width==8?raw&UINT64_C(0x7fffffffffffffff):(uint64_t)((uint32_t)raw&UINT32_C(0x7fffffff));
 uint64_t tiny=width==8?UINT64_C(0x0010000000000000):UINT64_C(0x00800000);
 uint64_t huge=width==8?UINT64_C(0x7ff0000000000000):UINT64_C(0x7f800000);
 uint64_t qbit=width==8?UINT64_C(0x0008000000000000):UINT64_C(0x00400000);
 uint64_t qnan=width==8?UINT64_C(0xfff8000000000000):UINT64_C(0xffc00000);
 /* Signalling NaN remains an explicit stop before any guest state change. */
 if(magnitude>huge&&!(raw&qbit))return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 /* C99 Annex F: quiet NaN propagates payload/sign with no exception flags. */
 if(magnitude>huge){c->rip=ret;c->r[4]+=8;return SE_OK;}
 unsigned sign=width==8?(unsigned)(raw>>63):(unsigned)((uint32_t)raw>>31);
 uint64_t one=width==8?UINT64_C(0x3ff0000000000000):UINT64_C(0x3f800000);
 /* C99 Annex F signed-infinity rows (atan/atanf continue to native libm -> +-pi/2). */
 if(magnitude==huge&&op!=SE_L1_ATAN&&op!=SE_L1_ATANF){
  uint64_t out=qnan;uint32_t st=UINT32_C(0x01);
  if(op==SE_L1_CEIL||op==SE_L1_CEILF||op==SE_L1_FLOOR){out=raw;st=0;}
  else if(op==SE_L1_EXP||op==SE_L1_EXPF){out=sign?0:huge;st=0;}
  else if(!sign&&(op==SE_L1_SQRT||op==SE_L1_SQRTF||op==SE_L1_LOG||op==SE_L1_LOG2||op==SE_L1_LOG10F)){out=huge;st=0;}
  se_setlane(c->xmm[0],0,width,out);c->mxcsr|=st;c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 /* Per-op domain, pole, overflow/underflow and exact-zero documentation. */
 int zero_ok=0,exp_uf_ok=0;
 switch(op){
 case SE_L1_SQRT: case SE_L1_SQRTF:
  if(sign&&magnitude){se_setlane(c->xmm[0],0,width,qnan);c->mxcsr|=UINT32_C(0x01);c->rip=ret;c->r[4]+=8;return SE_OK;}
  zero_ok=!magnitude; break;
 case SE_L1_CEIL: case SE_L1_CEILF: case SE_L1_FLOOR: zero_ok=magnitude<one; break; /* ceil(-0.5)=-0, floor(0.5)=+0 */
 case SE_L1_EXP: case SE_L1_EXPF: {
  uint64_t ovf=width==8?UINT64_C(0x40862e42fefa39f0):UINT64_C(0x42b17218);
  uint64_t ufs=width==8?UINT64_C(0x4086232bdd7abcd3):UINT64_C(0x42aeac50);
  uint64_t ufz=width==8?UINT64_C(0x40874910d52d3052):UINT64_C(0x42cff1b5);
  if(!sign&&magnitude>=ovf){se_setlane(c->xmm[0],0,width,huge);c->mxcsr|=UINT32_C(0x28);c->rip=ret;c->r[4]+=8;return SE_OK;}
  if(sign&&magnitude>=ufz){se_setlane(c->xmm[0],0,width,0);c->mxcsr|=UINT32_C(0x30);c->rip=ret;c->r[4]+=8;return SE_OK;}
  if(sign&&magnitude>=ufs){exp_uf_ok=1;zero_ok=1;}
  break;
 }
 case SE_L1_LOG: case SE_L1_LOG2: case SE_L1_LOG10F:
  if(!magnitude){se_setlane(c->xmm[0],0,width,signbit|huge);c->mxcsr|=UINT32_C(0x04);c->rip=ret;c->r[4]+=8;return SE_OK;}
  if(sign){se_setlane(c->xmm[0],0,width,qnan);c->mxcsr|=UINT32_C(0x01);c->rip=ret;c->r[4]+=8;return SE_OK;}
  zero_ok=raw==one; break;
 case SE_L1_ATAN: case SE_L1_ATANF: zero_ok=!magnitude; break;
 case SE_L1_SIN: case SE_L1_SINF: case SE_L1_TAN: zero_ok=!magnitude; break;
 case SE_L1_ASINF: case SE_L1_ASIN:
  if(magnitude>one){se_setlane(c->xmm[0],0,width,qnan);c->mxcsr|=UINT32_C(0x01);c->rip=ret;c->r[4]+=8;return SE_OK;}
  zero_ok=!magnitude; break;
 case SE_L1_COS: break;
 case SE_L1_ACOS: case SE_L1_ACOSF:
  if(magnitude>one){se_setlane(c->xmm[0],0,width,qnan);c->mxcsr|=UINT32_C(0x01);c->rip=ret;c->r[4]+=8;return SE_OK;}
  zero_ok=raw==one; break;
 default: return c->error=SE_TARGET;
 }
 /* Subnormal and tiny-normal exact RN shortcuts (check_trig_subnormal64). */
 if((op==SE_L1_COS||op==SE_L1_EXP||op==SE_L1_EXPF)&&magnitude&&magnitude<tiny){
  se_setlane(c->xmm[0],0,width,one);c->mxcsr|=UINT32_C(0x20);c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 if((op==SE_L1_ASINF||op==SE_L1_ATANF||op==SE_L1_ASIN||op==SE_L1_ATAN||op==SE_L1_SINF||op==SE_L1_SIN||op==SE_L1_TAN)&&magnitude&&magnitude<tiny){
  c->mxcsr|=UINT32_C(0x30);c->rip=ret;c->r[4]+=8;return SE_OK; /* xmm0 lane already holds x */
 }
 if((op==SE_L1_ASINF||op==SE_L1_ATANF||op==SE_L1_ASIN||op==SE_L1_ATAN)&&magnitude>=tiny&&
    magnitude<(width==4?UINT64_C(0x39800000):op==SE_L1_ATAN?UINT64_C(0x3e40000000000000):UINT64_C(0x3e50000000000000))){
  c->mxcsr|=UINT32_C(0x20);c->rip=ret;c->r[4]+=8;return SE_OK; /* xmm0 lane already holds x */
 }
 int old_errno=errno;fenv_t saved;
 if(feholdexcept(&saved)){errno=old_errno;return c->error=SE_TARGET;}
 int environment_error=fesetenv(FE_DFL_ENV);if(!environment_error)environment_error=fesetround(FE_TONEAREST);
 int native_errno=0,raised=0;double dresult=0;float fresult=0;
 if(!environment_error){errno=0;
  if(width==8){double input;memcpy(&input,&raw,8);double(*volatile function)(double)=se_libm1_pick64(op);if(!function)environment_error=1;else dresult=function(input);}
  else{uint32_t bits=(uint32_t)raw;float input;memcpy(&input,&bits,4);float(*volatile function)(float)=se_libm1_pick32(op);if(!function)environment_error=1;else fresult=function(input);}
  native_errno=errno;raised=fetestexcept(FE_ALL_EXCEPT);
 }
 int restore_error=fesetenv(&saved);errno=old_errno;
 uint64_t output=0;if(width==8)memcpy(&output,&dresult,8);else{uint32_t fbits;memcpy(&fbits,&fresult,4);output=fbits;}
 uint64_t out_magnitude=width==8?output&UINT64_C(0x7fffffffffffffff):(uint64_t)((uint32_t)output&UINT32_C(0x7fffffff));
 if(exp_uf_ok&&!environment_error&&!restore_error&&(!native_errno||native_errno==ERANGE)&&!(raised&~(FE_INEXACT|FE_UNDERFLOW))&&out_magnitude<tiny){
  se_setlane(c->xmm[0],0,width,output);c->mxcsr|=UINT32_C(0x30);c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 if(environment_error||restore_error||native_errno||(raised&~FE_INEXACT)||out_magnitude>=huge||(out_magnitude&&out_magnitude<tiny)||(!out_magnitude&&!zero_ok))return c->error=SE_TARGET;
 se_setlane(c->xmm[0],0,width,output);
 c->mxcsr|=(raised&FE_INEXACT)?UINT32_C(0x20):0;
 c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
