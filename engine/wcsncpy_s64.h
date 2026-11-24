/* Typed Win64 UCRT wcsncpy_s(wchar_t* strDest,size_t numberOfElements,
 * const wchar_t* strSource,size_t count): UTF-16. Success path: D is the
 * lesser of count and wcslen(strSource); if D+1 elements fit, exactly D
 * source elements plus one NUL are written (no padding beyond that) and 0
 * is returned. count==_TRUNCATE (SIZE_MAX) copies as many source elements
 * as fit while leaving room for the NUL and returns STRUNCATE(80) when the
 * source was longer than what fit, else 0. NULL args, zero size, count==0
 * (UCRT special-cases it before validating; semantics not pinned here) and
 * D+1>numberOfElements are invalid-parameter paths -> explicit SE_TARGET
 * stop with state unchanged (release UCRT does not release-fill). errno is
 * not modelled. */
#ifndef SE64_WCSNCPY_S64_H
#define SE64_WCSNCPY_S64_H
#include "wcscpy_s64.h"
static inline int se_wcsncpy_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t dst=c->r[1],elems=c->r[2],src=c->r[8],count=c->r[9];
 if(!dst||!src||!elems||count==0)return c->error=SE_TARGET;
 uint64_t sl=0,ret=0;
 if(count==UINT64_MAX){ /* _TRUNCATE */
  uint64_t cap=elems-1;
  while(sl<cap){
   uint16_t w=(uint16_t)se_load(c,src+2*sl,2);if(c->error)return c->error;
   if(!w)break;
   ++sl;
  }
  if(sl==cap){ /* source exactly fills the buffer or must be truncated */
   uint16_t w=(uint16_t)se_load(c,src+2*sl,2);if(c->error)return c->error;
   if(w)ret=80;
  }
 }else{
  while(sl<count){
   uint16_t w=(uint16_t)se_load(c,src+2*sl,2);if(c->error)return c->error;
   if(!w)break;
   ++sl;
  }
  if(sl+1>elems)return c->error=SE_TARGET; /* buffer too small for D+1 */
 }
 uint64_t bytes=2*(sl+1);
 if(dst>UINT64_MAX-bytes)return c->error=SE_MEMORY;
 if(!se_wcscpy_s_span64(c,dst,bytes,1))return c->error=SE_MEMORY;
 for(uint64_t i=0;i<sl;++i){
  uint16_t w=(uint16_t)se_load(c,src+2*i,2);if(c->error)return c->error;
  se_store(c,dst+2*i,w,2);if(c->error)return c->error;
 }
 se_store(c,dst+2*sl,0,2);if(c->error)return c->error;
 uint64_t ra=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=ret;c->rip=ra;c->r[4]+=8;return SE_OK;
}
#endif
