/* Typed Win64 UCRT strncpy(char*dst,const char*src,size_t n): copy at most n
 * bytes of src, then NUL-pad dst up to exactly n bytes when src ends early;
 * dst is NOT terminated when src has no NUL in its first n bytes. Reads at
 * most n source bytes. Returns dst. Both spans are validated (dst writable
 * for n bytes, src readable for the copied span) before the first write, so
 * a fault leaves CPU state and guest memory unchanged. No errno case. */
#ifndef SE64_STRNCPY64_H
#define SE64_STRNCPY64_H
#include "runtime.h"
static inline int se_span_ok64(const SeCpu*c,uint64_t a,uint64_t n,int write){
 if(!n)return 1;
 if(a>UINT64_MAX-(n-1))return 0;
 for(size_t i=0;i<c->region_count;++i){
  const SeRegion*r=&c->regions[i];
  if(a>=r->base&&n<=r->size&&a-r->base<=r->size-n&&(!write||r->writable))return 1;
 }
 return 0;
}
static inline int se_strncpy_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t dst=c->r[1],src=c->r[2],n=c->r[8];
 if(!se_span_ok64(c,dst,n,1))return c->error=SE_MEMORY;
 uint64_t len=0;
 while(len<n){
  if(src>UINT64_MAX-len)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,src+len,1);if(c->error)return c->error;
  if(!ch)break;
  ++len;
 }
 for(uint64_t i=0;i<n;++i){
  unsigned ch=i<len?(unsigned)se_load(c,src+i,1):0;if(c->error)return c->error;
  se_store(c,dst+i,ch,1);if(c->error)return c->error;
 }
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=dst;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
