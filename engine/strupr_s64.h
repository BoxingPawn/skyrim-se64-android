/* Typed Win64 UCRT _strupr_s(char* str,size_t numberOfElements) in the
 * "C" locale: the only lowercase letters are 'a'..'z', folded to 'A'..'Z'
 * in place; the string must be NUL-terminated inside numberOfElements
 * bytes. Writes exactly wcslen? (strlen) bytes plus nothing else (the NUL
 * is already there) and returns 0. NULL string, zero size or no NUL inside
 * numberOfElements is the invalid-parameter path -> explicit SE_TARGET
 * stop with state unchanged. errno is not modelled. */
#ifndef SE64_STRUPR_S64_H
#define SE64_STRUPR_S64_H
#include "runtime.h"
static inline int se_strupr_s_span64(const SeCpu*c,uint64_t a,uint64_t n,int write){
 if(!n)return 1;
 if(a>UINT64_MAX-(n-1))return 0;
 for(size_t i=0;i<c->region_count;++i){
  const SeRegion*r=&c->regions[i];
  if(a>=r->base&&n<=r->size&&a-r->base<=r->size-n&&(!write||r->writable))return 1;
 }
 return 0;
}
static inline int se_strupr_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t str=c->r[1],size=c->r[2];
 if(!str||!size)return c->error=SE_TARGET;
 uint64_t len=0;
 while(len<size){
  unsigned ch=(unsigned)se_load(c,str+len,1);if(c->error)return c->error;
  if(!ch)break;
  ++len;
 }
 if(len>=size)return c->error=SE_TARGET; /* no NUL inside numberOfElements */
 if(!se_strupr_s_span64(c,str,len,1))return c->error=SE_MEMORY;
 for(uint64_t i=0;i<len;++i){
  unsigned ch=(unsigned)se_load(c,str+i,1);if(c->error)return c->error;
  se_store(c,str+i,ch>='a'&&ch<='z'?ch-32:ch,1);if(c->error)return c->error;
 }
 uint64_t ra=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=0;c->rip=ra;c->r[4]+=8;return SE_OK;
}
#endif
