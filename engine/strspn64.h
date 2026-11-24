/* Typed Win64 UCRT strspn/strcspn(const char*,const char*) in the unchanged
 * "C" locale: byte-membership sets (no multibyte state, bytes 0x80..0xff are
 * plain members), C-locale identical to glibc bytes. The control string is
 * read up to and including its NUL; the subject string is read until the
 * first byte that ends the segment (or its NUL). Returns size_t in RAX. */
#ifndef SE64_STRSPN64_H
#define SE64_STRSPN64_H
#include "runtime.h"
/* Build the 256-entry membership table from a NUL-terminated guest string. */
static inline int se_strset_build64(SeCpu*c,uint64_t setp,unsigned char*present){
 memset(present,0,256);
 for(uint64_t o=0;;++o){
  if(setp>UINT64_MAX-o)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,setp+o,1);if(c->error)return c->error;
  if(!ch)break;
  present[ch]=1;
 }
 return SE_OK;
}
static inline int se_strspn_import64(SeCpu*c){
 if(c->error)return c->error;
 unsigned char present[256];
 if(se_strset_build64(c,c->r[2],present))return c->error;
 uint64_t p=c->r[1],n=0;
 for(;;){
  if(p>UINT64_MAX-n)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,p+n,1);if(c->error)return c->error;
  if(!ch||!present[ch])break;
  ++n;
 }
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=n;c->rip=ret;c->r[4]+=8;return SE_OK;
}
static inline int se_strcspn_import64(SeCpu*c){
 if(c->error)return c->error;
 unsigned char present[256];
 if(se_strset_build64(c,c->r[2],present))return c->error;
 uint64_t p=c->r[1],n=0;
 for(;;){
  if(p>UINT64_MAX-n)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,p+n,1);if(c->error)return c->error;
  if(!ch||present[ch])break;
  ++n;
 }
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=n;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
