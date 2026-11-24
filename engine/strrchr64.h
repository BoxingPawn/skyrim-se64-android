/* Typed Win64 VCRUNTIME140 strrchr(const char* str,int c): guest pointer of
 * the last occurrence of (unsigned char)c in str, or of the terminating NUL
 * when c==0; NULL when the byte never occurs. Reads exactly the bytes up to
 * and including the terminator, nothing beyond. Pointer in RAX, no errno. */
#ifndef SE64_STRRCHR64_H
#define SE64_STRRCHR64_H
#include "runtime.h"
static inline int se_strrchr_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t p=c->r[1],ch=c->r[2]&0xff,res=0,found=0,i=0;
 for(;;){
  unsigned b=(unsigned)se_load(c,p+i,1);if(c->error)return c->error;
  if(b==ch){res=p+i;found=1;}
  if(!b)break;
  ++i;
 }
 uint64_t ra=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=found?res:0;c->rip=ra;c->r[4]+=8;return SE_OK;
}
#endif
