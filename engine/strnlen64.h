/* Typed Win64 UCRT strnlen(const char*,size_t): the number of bytes before
 * the first NUL, capped at maxlen. Reads at most maxlen guest bytes and never
 * beyond them, so a missing terminator inside the mapped window returns
 * maxlen instead of faulting. Returns size_t in RAX. No errno case exists. */
#ifndef SE64_STRNLEN64_H
#define SE64_STRNLEN64_H
#include "runtime.h"
static inline int se_strnlen_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t p=c->r[1],maxlen=c->r[2],n=0;
 while(n<maxlen){
  if(p>UINT64_MAX-n)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,p+n,1);if(c->error)return c->error;
  if(!ch)break;
  ++n;
 }
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=n;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
