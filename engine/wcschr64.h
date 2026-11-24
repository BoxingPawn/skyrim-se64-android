/* Typed Win64 VCRUNTIME140 wcschr(const wchar_t* str,wchar_t c): UTF-16,
 * 2 bytes per element; only the low 16 bits of the EDX argument are the
 * character. Guest pointer of the first element equal to c, or of the
 * terminating NUL when c==0; NULL when the character does not occur. Reads
 * 2-byte elements up to and including the terminator only. Pointer in RAX,
 * no errno. */
#ifndef SE64_WCSCHR64_H
#define SE64_WCSCHR64_H
#include "runtime.h"
static inline int se_wcschr_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t p=c->r[1],res=0,i=0;
 uint16_t ch=(uint16_t)(c->r[2]&0xffff);
 for(;;){
  if(p>UINT64_MAX-2*i)return c->error=SE_MEMORY;
  uint16_t w=(uint16_t)se_load(c,p+2*i,2);if(c->error)return c->error;
  if(w==ch){res=p+2*i;break;}
  if(!w)break;
  ++i;
 }
 uint64_t ra=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=res;c->rip=ra;c->r[4]+=8;return SE_OK;
}
#endif
