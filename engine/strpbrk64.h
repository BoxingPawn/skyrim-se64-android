/* Typed Win64 UCRT strpbrk(const char*,const char*): guest pointer of the
 * first subject byte that is a member of the control set, or NULL when the
 * subject NUL is reached first. Reads the whole control string and the
 * subject bytes up to that point. C locale, byte members, no errno case. */
#ifndef SE64_STRPBRK64_H
#define SE64_STRPBRK64_H
#include "runtime.h"
static inline int se_strpbrk_import64(SeCpu*c){
 if(c->error)return c->error;
 unsigned char present[256];memset(present,0,256);
 for(uint64_t o=0;;++o){
  if(c->r[2]>UINT64_MAX-o)return c->error=SE_MEMORY;
  unsigned m=(unsigned)se_load(c,c->r[2]+o,1);if(c->error)return c->error;
  if(!m)break;
  present[m]=1;
 }
 uint64_t p=c->r[1],hit=0;
 for(uint64_t n=0;;++n){
  if(p>UINT64_MAX-n)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,p+n,1);if(c->error)return c->error;
  if(!ch)break;
  if(present[ch]){hit=p+n;break;}
 }
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=hit;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
