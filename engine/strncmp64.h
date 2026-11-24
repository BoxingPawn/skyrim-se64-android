/* Typed Win64 UCRT strncmp(const char*,const char*,size_t): compares at most
 * count bytes, stopping at the first difference or NUL, reading only those
 * guest bytes. Returns the unsigned first-byte difference as a 32-bit int;
 * only its sign is the documented C contract (no UCRT DLL replay claimed). */
#ifndef SE64_STRNCMP64_H
#define SE64_STRNCMP64_H
#include "runtime.h"
static inline int se_strncmp_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t a=c->r[1],b=c->r[2],count=c->r[8];int result=0;
 for(uint64_t i=0;i<count;++i){
  if(a>UINT64_MAX-i||b>UINT64_MAX-i)return c->error=SE_MEMORY;
  unsigned x=(unsigned)se_load(c,a+i,1);if(c->error)return c->error;
  unsigned y=(unsigned)se_load(c,b+i,1);if(c->error)return c->error;
  if(x!=y){result=(int)x-(int)y;break;}
  if(!x)break;
 }
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=(uint32_t)result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
