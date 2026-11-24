/* Typed Win64 UCRT strncat_s(char* strDest,size_t numberOfElements,
 * const char* strSource,size_t count): documented success path only.
 * strDest must already be NUL-terminated inside numberOfElements; the
 * appended span (strnlen(strSource,count) bytes) plus the terminating NUL
 * must fit in the remaining room, and strSource/strDest must not overlap.
 * count==_TRUNCATE (SIZE_MAX) appends as much as fits and returns
 * STRUNCATE(80) when the source was longer than what fit. Writes exactly
 * srcLen+1 bytes at strDest+dstLen, nothing else. NULL args, empty size,
 * unterminated destination, a result that does not fit, count==0 and
 * overlapping spans are invalid-parameter/truncation paths -> explicit
 * SE_TARGET stop before any state change (release UCRT writes nothing
 * there). errno is not modelled. */
#ifndef SE64_STRNCAT_S64_H
#define SE64_STRNCAT_S64_H
#include "runtime.h"
static inline int se_strncat_s_span64(const SeCpu*c,uint64_t a,uint64_t n,int write){
 if(!n)return 1;
 if(a>UINT64_MAX-(n-1))return 0;
 for(size_t i=0;i<c->region_count;++i){
  const SeRegion*r=&c->regions[i];
  if(a>=r->base&&n<=r->size&&a-r->base<=r->size-n&&(!write||r->writable))return 1;
 }
 return 0;
}
static inline int se_strncat_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t dst=c->r[1],size=c->r[2],src=c->r[8],count=c->r[9];
 if(!dst||!src||!size||count==0)return c->error=SE_TARGET;
 uint64_t dlen=0;
 while(dlen<size){
  unsigned ch=(unsigned)se_load(c,dst+dlen,1);if(c->error)return c->error;
  if(!ch)break;
  ++dlen;
 }
 if(dlen>=size)return c->error=SE_TARGET; /* unterminated destination */
 uint64_t room=size-dlen,ret=0,sl=0;
 if(count==UINT64_MAX){ /* _TRUNCATE */
  uint64_t cap=room-1;
  while(sl<cap){
   unsigned ch=(unsigned)se_load(c,src+sl,1);if(c->error)return c->error;
   if(!ch)break;
   ++sl;
  }
  if(sl==cap){ /* exactly fits (source NUL at cap) or truncated */
   unsigned ch=(unsigned)se_load(c,src+sl,1);if(c->error)return c->error;
   if(ch)ret=80;
  }
 }else{
  while(sl<count){
   unsigned ch=(unsigned)se_load(c,src+sl,1);if(c->error)return c->error;
   if(!ch)break;
   ++sl;
  }
  if(sl+1>room)return c->error=SE_TARGET; /* no room for the terminator */
 }
 uint64_t ws=src,dspan=dst+dlen,bytes=sl+1;
 if(bytes-1>UINT64_MAX-dspan||bytes-1>UINT64_MAX-ws)return c->error=SE_MEMORY;
 if((ws<dspan&&ws+bytes>dspan)||(dspan<ws&&dspan+bytes>ws))return c->error=SE_TARGET;
 if(!se_strncat_s_span64(c,dspan,bytes,1))return c->error=SE_MEMORY;
 for(uint64_t i=0;i<sl;++i){
  unsigned ch=(unsigned)se_load(c,src+i,1);if(c->error)return c->error;
  se_store(c,dspan+i,ch,1);if(c->error)return c->error;
 }
 se_store(c,dspan+sl,0,1);if(c->error)return c->error;
 uint64_t ra=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=ret;c->rip=ra;c->r[4]+=8;return SE_OK;
}
#endif
