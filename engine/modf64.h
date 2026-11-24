/* Typed Win64 modf/modff (XMM0 value, RDX full64 out pointer). Exact bit
 * decomposition for every finite input, including subnormals, and infinities.
 * Integer-only: split is exact, signed zero is preserved, native fenv/errno
 * and private guest MXCSR are untouched. RN/allmasked/noDAZFTZ profile.
 * NaN quieting/_matherr remains an explicit stop without a Windows oracle. */
#ifndef SE64_MODF64_H
#define SE64_MODF64_H
#include "runtime.h"
static inline int se_native_modf_import64(SeCpu*c,unsigned width){
 if(c->error)return c->error;
 if(width!=4&&width!=8)return c->error=SE_TARGET;
 if((c->mxcsr&~UINT32_C(0x3f))!=UINT32_C(0x1f80))return c->error=SE_TARGET;
 unsigned fraction_bits=width==8?52:23,bias=width==8?1023:127;
 uint64_t signbit=width==8?UINT64_C(0x8000000000000000):UINT64_C(0x80000000),inf=width==8?UINT64_C(0x7ff0000000000000):UINT64_C(0x7f800000),qbit=width==8?UINT64_C(0x0008000000000000):UINT64_C(0x00400000);
 uint64_t raw=se_lane(c->xmm[0],0,width),mag=raw&~signbit,sign=raw&signbit,integer,fraction;
 if(mag>inf&&!(raw&qbit))return c->error=SE_TARGET;
 unsigned exponent=(unsigned)(mag>>fraction_bits);
 if(mag>inf){integer=raw;fraction=raw;}
 else if(exponent<bias){integer=sign;fraction=raw;}
 else if(exponent>=bias+fraction_bits){integer=raw;fraction=sign;}
 else{
  unsigned shift=bias+fraction_bits-exponent;uint64_t mask=(UINT64_C(1)<<shift)-1,remainder=raw&mask;
  integer=raw&~mask;fraction=sign;
  if(remainder){while(!(remainder&(UINT64_C(1)<<fraction_bits))){remainder<<=1;--exponent;}
   fraction=sign|((uint64_t)exponent<<fraction_bits)|(remainder&((UINT64_C(1)<<fraction_bits)-1));}
 }
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!se_ptr(c,c->r[2],width,1))return c->error;
 se_store(c,c->r[2],integer,width);if(c->error)return c->error;
 se_setlane(c->xmm[0],0,width,fraction);c->rip=ret;c->r[4]+=8;return SE_OK;
}
static inline int se_modf_import64(SeCpu*c){return se_native_modf_import64(c,8);}
static inline int se_modff_import64(SeCpu*c){return se_native_modf_import64(c,4);}
#endif
