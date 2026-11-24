/* Typed Win64 UCRT wcscat_s(wchar_t* strDest,size_t numberOfElements,
 * const wchar_t* strSource): UTF-16. strDest must already be NUL-terminated
 * inside numberOfElements elements; the appended source including its NUL
 * must fit in the remaining room, no overlap. Success path writes exactly
 * wcslen(source)+1 elements at strDest+dstLen and returns 0. NULL args,
 * zero size, unterminated destination, result too long and overlapping
 * spans are invalid-parameter paths -> explicit SE_TARGET stop with state
 * unchanged. errno is not modelled. */
#ifndef SE64_WCSCAT_S64_H
#define SE64_WCSCAT_S64_H
#include "wcscpy_s64.h"
static inline int se_wcscat_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t dst=c->r[1],elems=c->r[2],src=c->r[8];
 if(!dst||!src||!elems)return c->error=SE_TARGET;
 uint64_t dlen=0;
 while(dlen<elems){
  uint16_t w=(uint16_t)se_load(c,dst+2*dlen,2);if(c->error)return c->error;
  if(!w)break;
  ++dlen;
 }
 if(dlen>=elems)return c->error=SE_TARGET; /* unterminated destination */
 uint64_t room=elems-dlen,sl=0;
 while(sl<room){
  uint16_t w=(uint16_t)se_load(c,src+2*sl,2);if(c->error)return c->error;
  if(!w)break;
  ++sl;
 }
 if(sl>=room)return c->error=SE_TARGET; /* no room for the terminator */
 uint64_t dspan=dst+2*dlen,bytes=2*(sl+1);
 if(dspan>UINT64_MAX-bytes)return c->error=SE_MEMORY;
 if((src<dspan&&src+bytes>dspan)||(dspan<src&&dspan+bytes>src))return c->error=SE_TARGET;
 if(!se_wcscpy_s_span64(c,dspan,bytes,1))return c->error=SE_MEMORY;
 for(uint64_t i=0;i<=sl;++i){
  uint16_t w=(uint16_t)se_load(c,src+2*i,2);if(c->error)return c->error;
  se_store(c,dspan+2*i,w,2);if(c->error)return c->error;
 }
 uint64_t ra=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=0;c->rip=ra;c->r[4]+=8;return SE_OK;
}
#endif
