/* Shared typed Win64 TWO-argument math-import adapter (XMM0,XMM1) using the
 * genuine native libm, NOT a Windows UCRT bit/errno oracle.
 * round21:se64-glm-crtmath
 * Declared profile: guest MXCSR RN/all-masked/no-DAZ/no-FTZ, both inputs
 * finite including subnormals, per-op domain below, result finite and
 * normal or one documented exact zero, native errno==0 and only FE_INEXACT
 * raised (mapped to guest MXCSR PE). Everything else stops with SE_TARGET
 * BEFORE any guest state change. errno paths (UCRT EDOM/ERANGE) are NOT
 * modelled: they stop. Upper lanes and all other SeCpu fields preserved. */
#ifndef SE64_NATIVE_LIBM2_64_H
#define SE64_NATIVE_LIBM2_64_H
#include "runtime.h"
#include <math.h>
#include <fenv.h>
#include <errno.h>
enum{SE_L2_ATAN2,SE_L2_ATAN2F,SE_L2_FMOD,SE_L2_FMODF,SE_L2_POW,SE_L2_FMINF};
static inline double(*se_libm2_pick64(unsigned op))(double,double){
 switch(op){case SE_L2_ATAN2:return atan2;case SE_L2_FMOD:return fmod;case SE_L2_POW:return pow;default:return 0;}
}
static inline float(*se_libm2_pick32(unsigned op))(float,float){
 switch(op){case SE_L2_ATAN2F:return atan2f;case SE_L2_FMODF:return fmodf;case SE_L2_FMINF:return fminf;default:return 0;}
}
static inline uint64_t se_l2_mag(uint64_t raw,unsigned width){return width==8?raw&UINT64_C(0x7fffffffffffffff):(uint64_t)((uint32_t)raw&UINT32_C(0x7fffffff));}
static inline unsigned se_l2_sign(uint64_t raw,unsigned width){return width==8?(unsigned)(raw>>63):(unsigned)((uint32_t)raw>>31);}
/* Pure-integer parity test for a finite nonzero IEEE binary32/binary64 value:
 * 0 = non-integer, 1 = odd integer, 2 = even integer. */
static inline int se_l2_int_parity(uint64_t raw,unsigned width){
 unsigned fbits=width==8?52u:23u;int bias=width==8?1023:127;
 uint64_t mag=se_l2_mag(raw,width);int e=(int)(mag>>fbits)-bias;
 if(e<0)return 0;
 if(e>(int)fbits)return 2;
 if(e==(int)fbits)return (raw&1)?1:2;
 unsigned f=fbits-(unsigned)e;uint64_t fmask=(UINT64_C(1)<<f)-1;
 if(raw&fmask)return 0;
 if(e==0)return 1;
 return ((raw>>f)&1)?1:2;
}
/* Tight integer-exponent upper bound: can pow(x,y) overflow or underflow? */
static inline int se_l2_pow_range_ok(uint64_t m0,uint64_t m1){
 if(!m0||!m1||m0==UINT64_C(0x3ff0000000000000))return 0;
 int ex=m0<UINT64_C(0x0010000000000000)?-1074:(int)(m0>>52)-1023;
 int ey=m1<UINT64_C(0x0010000000000000)?-1074:(int)(m1>>52)-1023;
 uint64_t max_log=m0<UINT64_C(0x0010000000000000)?1074u:(uint64_t)(ex<0?-ex:ex+1);
 if(ey>=10)return 1;
 if(ey<-11)return 0;
 return (max_log<<(unsigned)(ey+11))>=(UINT64_C(1018)<<10);
}
static inline int se_native_libm2_import64(SeCpu*c,unsigned op,unsigned width){
 if(c->error)return c->error;
 if(width!=4&&width!=8)return c->error=SE_TARGET;
 if((c->mxcsr&~UINT32_C(0x3f))!=UINT32_C(0x1f80))return c->error=SE_TARGET;
 uint64_t signbit=width==8?UINT64_C(0x8000000000000000):UINT64_C(0x80000000);
 uint64_t tiny=width==8?UINT64_C(0x0010000000000000):UINT64_C(0x00800000);
 uint64_t huge=width==8?UINT64_C(0x7ff0000000000000):UINT64_C(0x7f800000);
 uint64_t qbit=width==8?UINT64_C(0x0008000000000000):UINT64_C(0x00400000);
 uint64_t one=width==8?UINT64_C(0x3ff0000000000000):UINT64_C(0x3f800000);
 uint64_t qnan=width==8?UINT64_C(0xfff8000000000000):UINT64_C(0xffc00000);
 uint64_t raw0=se_lane(c->xmm[0],0,width),raw1=se_lane(c->xmm[1],0,width);
 uint64_t m0=se_l2_mag(raw0,width),m1=se_l2_mag(raw1,width);
 unsigned s0=se_l2_sign(raw0,width),s1=se_l2_sign(raw1,width);
 int snan0=m0>huge&&!(raw0&qbit),snan1=m1>huge&&!(raw1&qbit);
 int atan2_op=op==SE_L2_ATAN2||op==SE_L2_ATAN2F,atan2_nan=0,atan2_uf_ok=0,pow_range_ok=0;
 if((snan0||snan1)&&!atan2_op)return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 int zero_ok=0;
 switch(op){
 case SE_L2_ATAN2: case SE_L2_ATAN2F:
  atan2_nan=m0>huge||m1>huge;
  zero_ok=(!m0&&!s1)||(m1==huge&&!s1&&m0<huge);
  if(m0&&m0<huge&&m1&&m1<huge&&!s1){
   unsigned fbits=width==8?52u:23u;int bias=width==8?1023:127;
   int e0=(int)(m0>>fbits),e1=(int)(m1>>fbits);
   if(e0==0||(e0-e1<=2-bias))atan2_uf_ok=1;
  }
  break;
 case SE_L2_FMOD: case SE_L2_FMODF:
  if(m0>huge){se_setlane(c->xmm[0],0,width,raw0);c->rip=ret;c->r[4]+=8;return SE_OK;}
  if(m1>huge){se_setlane(c->xmm[0],0,width,raw1);c->rip=ret;c->r[4]+=8;return SE_OK;}
  if(m0==huge||!m1){se_setlane(c->xmm[0],0,width,qnan);c->mxcsr|=UINT32_C(0x01);c->rip=ret;c->r[4]+=8;return SE_OK;}
  if(m1==huge){se_setlane(c->xmm[0],0,width,raw0);c->rip=ret;c->r[4]+=8;return SE_OK;}
  zero_ok=1; break;
 case SE_L2_POW:
  if(m0>huge||m1>huge){
   uint64_t out=(raw0==one||!m1)?one:(m0>huge?raw0:raw1);
   se_setlane(c->xmm[0],0,width,out);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
  if(m0==huge||m1==huge){
   uint64_t out;
   if(!m1)out=one;
   else if(m1==huge){
    if(m0==one)out=one;
    else out=((m0>one)^(s1!=0))?huge:0;
   }else{
    int odd=se_l2_int_parity(raw1,width)==1;
    uint64_t rs=(s0&&odd)?signbit:0;
    out=s1?rs:(rs|huge);
   }
   se_setlane(c->xmm[0],0,width,out);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
  if(!m0&&m1&&s1){
   int odd=se_l2_int_parity(raw1,width)==1;
   uint64_t out=((s0&&odd)?signbit:0)|huge;
   se_setlane(c->xmm[0],0,width,out);c->mxcsr|=UINT32_C(0x04);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
  if(s0&&m0&&m1&&se_l2_int_parity(raw1,width)==0){
   se_setlane(c->xmm[0],0,width,qnan);c->mxcsr|=UINT32_C(0x01);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
  if(!m0)zero_ok=!!m1;
  pow_range_ok=se_l2_pow_range_ok(m0,m1);
  break;
 case SE_L2_FMINF:
  if(m0>huge||m1>huge){
   uint64_t out=m0>huge?(m1>huge?raw0:raw1):raw0;
   se_setlane(c->xmm[0],0,width,out);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
  if(m0==huge||m1==huge){
   uint64_t out=(m0==huge&&s0)?raw0:(m1==huge&&s1)?raw1:(m0==huge?raw1:raw0);
   se_setlane(c->xmm[0],0,width,out);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
  if(!m0&&!m1&&s0!=s1){
   se_setlane(c->xmm[0],0,width,signbit);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
  zero_ok=1; break;
 default: return c->error=SE_TARGET;
 }
 int old_errno=errno;fenv_t saved;
 if(feholdexcept(&saved)){errno=old_errno;return c->error=SE_TARGET;}
 int environment_error=fesetenv(FE_DFL_ENV);if(!environment_error)environment_error=fesetround(FE_TONEAREST);
 int native_errno=0,raised=0;double dresult=0;float fresult=0;
 if(!environment_error){errno=0;
  if(width==8){double a,b;memcpy(&a,&raw0,8);memcpy(&b,&raw1,8);double(*volatile function)(double,double)=se_libm2_pick64(op);if(!function)environment_error=1;else dresult=function(a,b);}
  else{uint32_t aa=(uint32_t)raw0,bb=(uint32_t)raw1;float a,b;memcpy(&a,&aa,4);memcpy(&b,&bb,4);float(*volatile function)(float,float)=se_libm2_pick32(op);if(!function)environment_error=1;else fresult=function(a,b);}
  native_errno=errno;raised=fetestexcept(FE_ALL_EXCEPT);
 }
 int restore_error=fesetenv(&saved);errno=old_errno;
 uint64_t output=0;
 if(width==8)memcpy(&output,&dresult,8);else{uint32_t fbits;memcpy(&fbits,&fresult,4);output=fbits;}
 uint64_t om=se_l2_mag(output,width);
 if(snan0||snan1)return c->error=SE_TARGET;
 if(atan2_uf_ok&&!environment_error&&!restore_error&&(!native_errno||native_errno==ERANGE)&&!(raised&~(FE_INEXACT|FE_UNDERFLOW))&&om<tiny){
  se_setlane(c->xmm[0],0,width,output);c->mxcsr|=UINT32_C(0x30);c->rip=ret;c->r[4]+=8;return SE_OK;
 }
 if(pow_range_ok&&!environment_error&&!restore_error&&(!native_errno||native_errno==ERANGE)){
  if(om==huge&&!(raised&~(FE_OVERFLOW|FE_INEXACT))){
   se_setlane(c->xmm[0],0,width,output);c->mxcsr|=UINT32_C(0x28);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
  if(om<tiny&&!(raised&~(FE_UNDERFLOW|FE_INEXACT))){
   se_setlane(c->xmm[0],0,width,output);c->mxcsr|=UINT32_C(0x30);c->rip=ret;c->r[4]+=8;return SE_OK;
  }
 }
 if(environment_error||restore_error||native_errno||(raised&~FE_INEXACT)||(om>=huge&&!(atan2_nan&&om>huge))||(om&&om<tiny&&op!=SE_L2_FMINF&&op!=SE_L2_FMOD&&op!=SE_L2_FMODF)||(!om&&!zero_ok))return c->error=SE_TARGET;
 if(op==SE_L2_FMINF&&output!=raw0&&output!=raw1)return c->error=SE_TARGET; /* fmin must return one argument bit-exactly */
 se_setlane(c->xmm[0],0,width,output);
 c->mxcsr|=(raised&FE_INEXACT)?UINT32_C(0x20):0;
 c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
