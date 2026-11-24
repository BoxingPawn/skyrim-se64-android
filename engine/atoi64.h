/* Typed Win64 UCRT atoi/atol (both 32-bit) in the unchanged "C" locale:
 * skip C isspace (TAB..CR, SPACE), one optional sign, decimal digits up to the
 * first non-digit; no digits returns 0. Reads only those guest bytes. Values
 * outside INT32 range would clamp and set errno=ERANGE in UCRT; errno is not
 * modelled here, so that case stops instead of being claimed. */
#ifndef SE64_ATOI64_H
#define SE64_ATOI64_H
#include "runtime.h"
static inline int se_atoi_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t p=c->r[1];unsigned ch;
 for(;;){ch=(unsigned)se_load(c,p,1);if(c->error)return c->error;if(ch==' '||(ch>=9&&ch<=13)){if(p==UINT64_MAX)return c->error=SE_MEMORY;++p;continue;}break;}
 int negative=0;if(ch=='+'||ch=='-'){negative=ch=='-';if(p==UINT64_MAX)return c->error=SE_MEMORY;++p;ch=(unsigned)se_load(c,p,1);if(c->error)return c->error;}
 int64_t value=0;
 while(ch>='0'&&ch<='9'){
  value=value*10+(ch-'0');if(value>INT64_C(2147483648))return c->error=SE_TARGET;
  if(p==UINT64_MAX)return c->error=SE_MEMORY;++p;ch=(unsigned)se_load(c,p,1);if(c->error)return c->error;
 }
 if(negative)value=-value;if(value>INT32_MAX)return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=(uint32_t)(int32_t)value;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
