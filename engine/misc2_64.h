/* Lift extension helpers (lift_ext_misc2). RDTSC: declared profile of a constant 3.0 GHz
 * invariant TSC derived from the host monotonic clock (monotonic across guest threads, like
 * an invariant TSC; absolute value is environment-defined). CVTTPD2DQ: two F64 lanes ->
 * int32 by truncation through the full SoftFloat profile (DAZ, IE/PE, integer indefinite);
 * upper 64 bits zero; an unmasked raised flag stops with destination and MXCSR unchanged. */
#ifndef SE64_MISC2_64_H
#define SE64_MISC2_64_H
#include <time.h>
static inline int se_rdtsc64(SeCpu*c){
 if(c->error)return c->error;
 struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return c->error=SE_TARGET;
 uint64_t ticks=((uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec)*3u;
 c->r[0]=(uint32_t)ticks;c->r[2]=ticks>>32;return SE_OK;
}
static inline int se_cvttpd2dq64(SeCpu*c,uint8_t*dst,const uint8_t*src){
 if(c->error)return c->error;
 uint32_t saved=c->mxcsr;uint8_t out[16]={0};
 for(unsigned j=0;j<2;++j){uint64_t a,t=0;memcpy(&a,src+8*j,8);
  if(se_fp_scalar(c,SE_FP_F64_I32_TRUNC,a,0,&t)){c->mxcsr=saved;return c->error;}
  uint32_t v=(uint32_t)t;memcpy(out+4*j,&v,4);}
 memcpy(dst,out,16);return SE_OK;
}
#endif
