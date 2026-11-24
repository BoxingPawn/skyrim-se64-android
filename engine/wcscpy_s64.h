/* Typed Win64 UCRT wcscpy_s(wchar_t* strDest,size_t numberOfElements,
 * const wchar_t* strSource): UTF-16, 2 bytes per element. Success path:
 * the source including its NUL fits in numberOfElements elements; exactly
 * wcslen+1 elements are written, the buffer is not padded further and
 * returns 0. NULL args, zero size or a source without a NUL inside
 * numberOfElements elements is the buffer-too-small/invalid-parameter path
 * -> explicit SE_TARGET stop before any state change (release UCRT writes
 * nothing; the real release loop writes as it goes, so a fault mid-buffer
 * is a stop here with guest memory unchanged). errno is not modelled. */
#ifndef SE64_WCSCPY_S64_H
#define SE64_WCSCPY_S64_H
#include "runtime.h"
static inline int se_wcscpy_s_span64(const SeCpu*c,uint64_t a,uint64_t n,int write){
 if(!n)return 1;
 if(a>UINT64_MAX-(n-1))return 0;
 for(size_t i=0;i<c->region_count;++i){
  const SeRegion*r=&c->regions[i];
  if(a>=r->base&&n<=r->size&&a-r->base<=r->size-n&&(!write||r->writable))return 1;
 }
 return 0;
}
static inline int se_wcscpy_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t dst=c->r[1],elems=c->r[2],src=c->r[8];
 if(!dst||!src||!elems)return c->error=SE_TARGET;
 if(src>UINT64_MAX-2*elems)return c->error=SE_MEMORY;
 uint64_t sl=0;
 while(sl<elems){
  uint16_t w=(uint16_t)se_load(c,src+2*sl,2);if(c->error)return c->error;
  if(!w)break;
  ++sl;
 }
 if(sl>=elems)return c->error=SE_TARGET; /* source does not fit + NUL */
 if(dst>UINT64_MAX-2*(sl+1))return c->error=SE_MEMORY;
 if(!se_wcscpy_s_span64(c,dst,2*(sl+1),1))return c->error=SE_MEMORY;
 for(uint64_t i=0;i<=sl;++i){
  uint16_t w=(uint16_t)se_load(c,src+2*i,2);if(c->error)return c->error;
  se_store(c,dst+2*i,w,2);if(c->error)return c->error;
 }
 uint64_t ra=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=0;c->rip=ra;c->r[4]+=8;return SE_OK;
}
#endif
