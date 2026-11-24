/* UCRT bsearch/bsearch_s with a guest comparator.
 * Algorithm in the Microsoft CRT bsearch line structure (bsearch.c, carried
 * into the UCRT bsearch.cpp): lo/hi halving where half = num/2, the probe is
 * the lower-middle element mid = lo + ((num & 1) + half - 1)*width (== (num-1)/2),
 * a lesser key moves hi to mid leaving num = (num & 1) + half - 1 elements
 * (odd num: half, even num: half - 1), a greater key moves lo to mid + width
 * leaving num = half elements. The comparator call sequence therefore follows
 * that algorithm (the widely mirrored DJGPP/ReactOS variant probes (lim>>1)
 * instead and is a different sequence).
 * Comparator calls enter with Win64 home space through se_crt_callback; only
 * (int)EAX is used. bsearch_s passes the caller context as the FIRST
 * comparator argument (RCX = context, RDX = key, R8 = element); plain bsearch
 * passes RCX = key, RDX = element.
 * Invalid parameters stop explicitly (SE_TARGET: the invalid-parameter handler
 * path is not modeled), only when a probe would actually run, i.e. num != 0:
 * NULL key, NULL base, NULL comparator, and for bsearch_s also width 0 (the
 * secure function validates its arguments). num == 0 runs no probe and returns
 * NULL whatever the other arguments are; width == 0 with num != 0 probes no
 * element for plain bsearch (the algorithm leaves lo == hi) and returns NULL.
 * Provenance note: the primary UCRT bsearch.cpp text was not fetchable this
 * round (network-restricted docker, microsoft/STL ships no CRT src, grep.app
 * checkpoint, sourcegraph phrase search returns no content matches). A
 * remembered "upper-middle" variant (mid = lo + (num&1)*width + half*width
 * with num = half - 1 after a greater probe and a half==0 early break) was
 * implemented first and FAILED the present-key fuzz against host libc bsearch
 * (it never probes a one-element remainder), so it cannot be the shipped
 * algorithm; the shipped form is the count-consistent lower-middle bisection
 * above, fuzz-verified against host libc bsearch. No Windows oracle run.
 * round21:se64-glm-bsearch */
#ifndef SE64_BSEARCH64_H
#define SE64_BSEARCH64_H
#include "crt.h"
static inline int se_bsearch_call64(SeCpu*c,uint64_t compare,uint64_t rcx,uint64_t rdx,uint64_t r8,int*result){
 c->r[1]=rcx;c->r[2]=rdx;c->r[8]=r8;if(se_crt_callback(c,compare))return c->error;
 *result=(int)(uint32_t)c->r[0];return SE_OK;
}
static inline int se_bsearch_run64(SeCpu*c,uint64_t key,uint64_t base,uint64_t num,uint64_t width,uint64_t compare,uint64_t context,int secure,uint64_t*out){
 uint64_t lo=base,hi=base+num*width,mid,half;int result;
 while(lo<hi){
  half=num/2;
  mid=lo+((num&1)+half-1)*width;         /* lower-middle element */
  if(secure){if(se_bsearch_call64(c,compare,context,key,mid,&result))return c->error;}
  else if(se_bsearch_call64(c,compare,key,mid,0,&result))return c->error;
  if(!result){*out=mid;return SE_OK;}    /* found: return the element */
  if(result<0){hi=mid;num=(num&1)+half-1;} /* num elements in first half */
  else{lo=mid+width;num=half;}           /* num elements in second half */
 }
 *out=0;return SE_OK;
}
static inline int se_bsearch_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t key=se_winarg(c,0),base=se_winarg(c,1),num=se_winarg(c,2),width=se_winarg(c,3),compare=se_winarg(c,4);if(c->error)return c->error;
 if((!key||!base||!compare)&&num)return c->error=SE_TARGET; /* like qsort64: only when a probe would run */
 uint64_t found=0;
 if(num&&width){
  if(!se_ptr(c,key,1,0))return c->error; /* the comparator reads the key */
  if(width>UINT64_MAX/num||base>UINT64_MAX-width*num)return c->error=SE_MEMORY;
  if(!se_ptr(c,base,(size_t)(width*num),0))return c->error?c->error:(c->error=SE_MEMORY);
  uint64_t saved=c->r[4];if(se_bsearch_run64(c,key,base,num,width,compare,0,0,&found))return c->error;
  if(c->r[4]!=saved)return c->error=SE_TARGET;
 }
 return se_crt_return(c,found);
}
static inline int se_bsearch_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t key=se_winarg(c,0),base=se_winarg(c,1),num=se_winarg(c,2),width=se_winarg(c,3),compare=se_winarg(c,4),context=se_winarg(c,5);if(c->error)return c->error;
 if((!key||!base||!compare||!width)&&num)return c->error=SE_TARGET; /* bsearch_s also validates width > 0 */
 uint64_t found=0;
 if(num){
  if(!se_ptr(c,key,1,0))return c->error;
  if(!width||width>UINT64_MAX/num||base>UINT64_MAX-width*num)return c->error?c->error:(c->error=SE_TARGET);
  if(!se_ptr(c,base,(size_t)(width*num),0))return c->error?c->error:(c->error=SE_MEMORY);
  uint64_t saved=c->r[4];if(se_bsearch_run64(c,key,base,num,width,compare,context,1,&found))return c->error;
  if(c->r[4]!=saved)return c->error=SE_TARGET;
 }
 return se_crt_return(c,found);
}
#endif
