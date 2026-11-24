/* Independent finite binary32 C fmod, not IEEE remainder. Integer reduction
 * is exact, including subnormal results and signed zero. No host FP environment
 * dependency. Domain errors/NaNs/infinities/matherr are explicitly open. */
#ifndef SE64_MATH_CRT_H
#define SE64_MATH_CRT_H
#include "crt.h"
static inline int se_fmod32(SeCpu*c,uint32_t a,uint32_t b,uint32_t*out){
 if(c->error)return c->error;
 uint32_t sign=a&UINT32_C(0x80000000),x=a&UINT32_C(0x7fffffff),y=b&UINT32_C(0x7fffffff);
 if(x>=UINT32_C(0x7f800000)||y>=UINT32_C(0x7f800000)||!y)return c->error=SE_TARGET;
 if(x<y){*out=a;return SE_OK;}if(x==y){*out=sign;return SE_OK;}
 int ex=(int)(x>>23),ey=(int)(y>>23);uint32_t mx=x&UINT32_C(0x7fffff),my=y&UINT32_C(0x7fffff);
 if(ex)mx|=UINT32_C(0x800000);else{ex=1;while(!(mx&UINT32_C(0x800000))){mx<<=1;--ex;}}
 if(ey)my|=UINT32_C(0x800000);else{ey=1;while(!(my&UINT32_C(0x800000))){my<<=1;--ey;}}
 /* At most276 binary quotient steps for finite binary32 arguments. */
 while(ex>ey){if(mx>=my)mx-=my;if(!mx){*out=sign;return SE_OK;}mx<<=1;--ex;}
 if(mx>=my)mx-=my;if(!mx){*out=sign;return SE_OK;}
 while(!(mx&UINT32_C(0x800000))){mx<<=1;--ey;}
 if(ey>0)*out=sign|((uint32_t)ey<<23)|(mx&UINT32_C(0x7fffff));
 else{if(ey< -22)return c->error=SE_TARGET;*out=sign|(mx>>(1-ey));}
 return SE_OK;
}
/* Win64 float parameters/return use XMM0/XMM1 -> XMM0 low32. Preserving
 * volatile GPRs/flags/upper XMM and guest FP status is this provider's private
 * convention, not a claim about original UCRT volatile bits or errno errors. */
static inline int se_fmodf_import(SeCpu*c){
 if(c->error)return c->error;
 uint32_t a=(uint32_t)se_lane(c->xmm[0],0,4),b=(uint32_t)se_lane(c->xmm[1],0,4);
 uint32_t ma=a&UINT32_C(0x7fffffff),mb=b&UINT32_C(0x7fffffff);
 if((ma>UINT32_C(0x7f800000)&&!(a&UINT32_C(0x00400000)))||(mb>UINT32_C(0x7f800000)&&!(b&UINT32_C(0x00400000))))return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 uint32_t result=0,st=0;
 if(ma>UINT32_C(0x7f800000))result=a;
 else if(mb>UINT32_C(0x7f800000))result=b;
 else if(ma==UINT32_C(0x7f800000)||!mb){result=UINT32_C(0xffc00000);st=0x01;}
 else if(mb==UINT32_C(0x7f800000))result=a;
 else if(se_fmod32(c,a,b,&result))return c->error;
 se_setlane(c->xmm[0],0,4,result);c->mxcsr|=st;c->rip=ret;c->r[4]+=8;return SE_OK;
}
/* Binary64 version of exact integer long reduction. The quotient is never
 * materialized (it can need 2098 bits); all significands fit in 54 bits.
 * Finite x, finite nonzero y, including all subnormals. */
static inline int se_fmod_bits64(SeCpu*c,uint64_t a,uint64_t b,uint64_t*out){
 if(c->error)return c->error;
 uint64_t sign=a&UINT64_C(0x8000000000000000),x=a&UINT64_C(0x7fffffffffffffff),y=b&UINT64_C(0x7fffffffffffffff);
 if(x>=UINT64_C(0x7ff0000000000000)||y>=UINT64_C(0x7ff0000000000000)||!y)return c->error=SE_TARGET;
 if(x<y){*out=a;return SE_OK;}if(x==y){*out=sign;return SE_OK;}
 int ex=(int)(x>>52),ey=(int)(y>>52);uint64_t mx=x&UINT64_C(0xfffffffffffff),my=y&UINT64_C(0xfffffffffffff);
 if(ex)mx|=UINT64_C(0x10000000000000);else{ex=1;while(!(mx&UINT64_C(0x10000000000000))){mx<<=1;--ex;}}
 if(ey)my|=UINT64_C(0x10000000000000);else{ey=1;while(!(my&UINT64_C(0x10000000000000))){my<<=1;--ey;}}
 while(ex>ey){if(mx>=my)mx-=my;if(!mx){*out=sign;return SE_OK;}mx<<=1;--ex;}
 if(mx>=my)mx-=my;if(!mx){*out=sign;return SE_OK;}
 while(!(mx&UINT64_C(0x10000000000000))){mx<<=1;--ey;}
 if(ey>0)*out=sign|((uint64_t)ey<<52)|(mx&UINT64_C(0xfffffffffffff));
 else{if(ey< -51)return c->error=SE_TARGET;*out=sign|(mx>>(1-ey));}
 return SE_OK;
}
/* Exact result provider for the post-prefix fmod/fmodf imports. Unlike the
 * original cold-prefix adapter above, preflight the real return before any
 * output change. No native floating operations: native fenv/errno and the
 * private guest MXCSR convention are preserved even for subnormal operands.
 * Infinite divisor with finite numerator is exactly the numerator. NaNs,
 * infinite numerator and zero divisor still require guest errno/_matherr
 * plumbing and explicitly stop; no fabricated successful domain error. */
static inline int se_fmod_exact_import64(SeCpu*c,unsigned width){
 if(c->error)return c->error;
 if(width!=4&&width!=8)return c->error=SE_TARGET;
 if((c->mxcsr&~UINT32_C(0x3f))!=UINT32_C(0x1f80))return c->error=SE_TARGET;
 uint64_t a=se_lane(c->xmm[0],0,width),b=se_lane(c->xmm[1],0,width),result=0;
 uint64_t inf=width==8?UINT64_C(0x7ff0000000000000):UINT64_C(0x7f800000);
 uint64_t qbit=width==8?UINT64_C(0x0008000000000000):UINT64_C(0x00400000);
 uint64_t qnan=width==8?UINT64_C(0xfff8000000000000):UINT64_C(0xffc00000);
 uint64_t mask=width==8?UINT64_C(0x7fffffffffffffff):UINT64_C(0x7fffffff);
 uint64_t ma=a&mask,mb=b&mask;
 if((ma>inf&&!(a&qbit))||(mb>inf&&!(b&qbit)))return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 uint32_t st=0;
 if(ma>inf)result=a;
 else if(mb>inf)result=b;
 else if(ma==inf||!mb){result=qnan;st=UINT32_C(0x01);}
 else if(mb==inf)result=a;
 else if(width==8){if(se_fmod_bits64(c,a,b,&result))return c->error;}
 else{uint32_t r;if(se_fmod32(c,(uint32_t)a,(uint32_t)b,&r))return c->error;result=r;}
 se_setlane(c->xmm[0],0,width,result);c->mxcsr|=st;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
