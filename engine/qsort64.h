/* UCRT qsort(base,num,width,compare) with a guest comparator.
 * Algorithm transcribed from the public UCRT qsort.cpp (unchanged since VS2015): median of
 * lo/mid/hi, partition loop with the mid tracking swap, CUTOFF 8 shortsort (selection of the
 * maximum), explicit stack, smaller partition pushed. The result order of equal elements and
 * the comparator call sequence therefore follow that algorithm, not a host sort. Comparator
 * calls enter with Win64 home space through se_crt_callback; only (int)EAX is used.
 * Invalid parameters (NULL base with num!=0, width 0, NULL compare with num>=2) stop:
 * the invalid-parameter handler path is not modeled here. No Windows oracle run. */
#ifndef SE64_QSORT64_H
#define SE64_QSORT64_H
#include "crt.h"
#define SE_QSORT_CUTOFF 8u
#define SE_QSORT_STACK (8u*8u-2u)
static inline int se_qsort_compare64(SeCpu*c,uint64_t compare,uint64_t a,uint64_t b,int*result){
 c->r[1]=a;c->r[2]=b;if(se_crt_callback(c,compare))return c->error;*result=(int)(uint32_t)c->r[0];return SE_OK;
}
static inline int se_qsort_swap64(SeCpu*c,uint64_t a,uint64_t b,uint64_t width){
 if(a==b)return SE_OK;uint8_t*x=se_ptr(c,a,(size_t)width,1),*y=se_ptr(c,b,(size_t)width,1);if(!x||!y)return c->error?c->error:(c->error=SE_MEMORY);
 for(uint64_t i=0;i<width;++i){uint8_t t=x[i];x[i]=y[i];y[i]=t;}return SE_OK;
}
#define SE_QCMP(a,b,out) do{if(se_qsort_compare64(c,compare,(a),(b),&(out)))return c->error;}while(0)
#define SE_QSWAP(a,b) do{if(se_qsort_swap64(c,(a),(b),width))return c->error;}while(0)
static inline int se_qsort_short64(SeCpu*c,uint64_t lo,uint64_t hi,uint64_t width,uint64_t compare){
 while(hi>lo){uint64_t max=lo;for(uint64_t p=lo+width;p<=hi;p+=width){int r;SE_QCMP(p,max,r);if(r>0)max=p;}SE_QSWAP(max,hi);hi-=width;}
 return SE_OK;
}
static inline int se_qsort_run64(SeCpu*c,uint64_t base,uint64_t num,uint64_t width,uint64_t compare){
 uint64_t lostk[SE_QSORT_STACK],histk[SE_QSORT_STACK];int stkptr=0;
 uint64_t lo=base,hi=base+width*(num-1),mid,loguy,higuy;int r;
recurse:;
 uint64_t size=(hi-lo)/width+1;
 if(size<=SE_QSORT_CUTOFF){if(se_qsort_short64(c,lo,hi,width,compare))return c->error;}
 else{
  mid=lo+(size/2)*width;
  SE_QCMP(lo,mid,r);if(r>0)SE_QSWAP(lo,mid);
  SE_QCMP(lo,hi,r);if(r>0)SE_QSWAP(lo,hi);
  SE_QCMP(mid,hi,r);if(r>0)SE_QSWAP(mid,hi);
  loguy=lo;higuy=hi;
  for(;;){
   if(mid>loguy){do{loguy+=width;if(!(loguy<mid))break;SE_QCMP(loguy,mid,r);}while(r<=0);}
   if(mid<=loguy){do{loguy+=width;if(!(loguy<=hi))break;SE_QCMP(loguy,mid,r);}while(r<=0);}
   do{higuy-=width;if(!(higuy>mid))break;SE_QCMP(higuy,mid,r);}while(r>0);
   if(higuy<loguy)break;
   SE_QSWAP(loguy,higuy);
   if(mid==higuy)mid=loguy;
  }
  higuy+=width;
  if(mid<higuy){do{higuy-=width;if(!(higuy>mid))break;SE_QCMP(higuy,mid,r);}while(r==0);}
  if(mid>=higuy){do{higuy-=width;if(!(higuy>lo))break;SE_QCMP(higuy,mid,r);}while(r==0);}
  if((int64_t)(higuy-lo)>=(int64_t)(hi-loguy)){ /* ptrdiff_t: hi-loguy can be negative */
   if(lo<higuy){if(stkptr>=(int)SE_QSORT_STACK)return c->error=SE_TARGET;lostk[stkptr]=lo;histk[stkptr]=higuy;++stkptr;}
   if(loguy<hi){lo=loguy;goto recurse;}
  }else{
   if(loguy<hi){if(stkptr>=(int)SE_QSORT_STACK)return c->error=SE_TARGET;lostk[stkptr]=loguy;histk[stkptr]=hi;++stkptr;}
   if(lo<higuy){hi=higuy;goto recurse;}
  }
 }
 --stkptr;
 if(stkptr>=0){lo=lostk[stkptr];hi=histk[stkptr];goto recurse;}
 return SE_OK;
}
#undef SE_QCMP
#undef SE_QSWAP
static inline int se_qsort_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t base=se_winarg(c,0),num=se_winarg(c,1),width=se_winarg(c,2),compare=se_winarg(c,3);if(c->error)return c->error;
 if((!base&&num)||!width||(!compare&&num>=2))return c->error=SE_TARGET;
 if(num>=2){
  if(width>UINT64_MAX/num||base>UINT64_MAX-width*num)return c->error=SE_MEMORY;
  if(!se_ptr(c,base,(size_t)(width*num),1))return c->error?c->error:(c->error=SE_MEMORY);
  uint64_t saved=c->r[4];if(se_qsort_run64(c,base,num,width,compare))return c->error;
  if(c->r[4]!=saved)return c->error=SE_TARGET;
 }
 return se_crt_return(c,c->r[0]);
}
#endif
