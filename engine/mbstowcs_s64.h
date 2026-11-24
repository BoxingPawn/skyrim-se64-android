/* Typed Win64 UCRT errno_t mbstowcs_s(size_t*ret,wchar_t*dst,size_t words,
 * const char*src,size_t count), "C" locale ASCII profile: each byte 1..0x7f
 * widens to one UTF-16 unit; conversion stops at NUL or after count bytes
 * (_TRUNCATE = SIZE_MAX converts as much as fits). dst is always terminated;
 * *ret (if non-NULL) gets units written including the NUL. _TRUNCATE overflow
 * writes words-1 units, returns STRUNCATE(80). NULL dst returns the required
 * size with words==0. Bytes >=0x80, NULL src, (dst,0)/(NULL,words) pairs,
 * non-_TRUNCATE overflow (ERANGE through the invalid-parameter handler) stop before any write. Scans are bounded by guest memory and SIZE_T,
 * with no provider string-length ceiling. errno is not modelled. */
#ifndef SE64_MBSTOWCS_S64_H
#define SE64_MBSTOWCS_S64_H
#include "runtime.h"
#include "abi.h"
static inline int se_mbstowcs_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t retp=c->r[1],dst=c->r[2],words=c->r[8],src=c->r[9],count=se_winarg(c,4);
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!src||(dst&&!words)||(!dst&&words))return c->error=SE_TARGET;
 uint64_t n=0;
 for(;;){if(dst&&count!=UINT64_MAX&&n==count)break;if(src>UINT64_MAX-n)return c->error=SE_MEMORY;unsigned ch=(unsigned)se_load(c,src+n,1);if(c->error)return c->error;if(!ch)break;if(ch>=0x80)return c->error=SE_TARGET;++n;}
 uint64_t written,result=0;
 if(!dst){written=n+1;}
 else{
  uint64_t units=n;if(n+1>words){if(count!=UINT64_MAX)return c->error=SE_TARGET;units=words-1;result=80;}
  if(units>UINT64_MAX/2-1||dst>UINT64_MAX-2*(units+1)||!se_ptr(c,dst,2*(units+1),1))return c->error?c->error:(c->error=SE_MEMORY);
  if(retp&&!se_ptr(c,retp,8,1))return c->error;
  for(uint64_t i=0;i<units;++i){unsigned ch=(unsigned)se_load(c,src+i,1);se_store(c,dst+2*i,ch,2);}
  se_store(c,dst+2*units,0,2);if(c->error)return c->error;written=units+1;
 }
 if(retp){se_store(c,retp,written,8);if(c->error)return c->error;}
 c->r[0]=result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
/* errno_t mbsrtowcs_s(size_t*ret,wchar_t*dst,size_t words,const char**src,size_t count,mbstate_t*ps),
 * same "C" locale ASCII profile and stops as mbstowcs_s. count limits stored wide chars (here
 * equal to bytes). With dst, *src becomes NULL when the terminating NUL was converted, else
 * src+converted; without dst *src is unchanged. A non-NULL ps must be the initial 8-byte
 * mbstate_t (ASCII never changes it); other states stop. NULL *src stops. */
static inline int se_mbsrtowcs_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t retp=c->r[1],dst=c->r[2],words=c->r[8],srcp=c->r[9],count=se_winarg(c,4),ps=se_winarg(c,5);if(c->error)return c->error;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!srcp||(dst&&!words)||(!dst&&words))return c->error=SE_TARGET;
 uint64_t src=se_load(c,srcp,8);if(c->error)return c->error;if(!src)return c->error=SE_TARGET;
 if(ps){uint64_t state=se_load(c,ps,8);if(c->error)return c->error;if(state)return c->error=SE_TARGET;}
 uint64_t n=0;int terminated=0;
 for(;;){if(dst&&count!=UINT64_MAX&&n==count)break;if(src>UINT64_MAX-n)return c->error=SE_MEMORY;unsigned ch=(unsigned)se_load(c,src+n,1);if(c->error)return c->error;if(!ch){terminated=1;break;}if(ch>=0x80)return c->error=SE_TARGET;++n;}
 uint64_t written,result=0,units=n;
 if(!dst){written=n+1;}
 else{
  if(n+1>words){if(count!=UINT64_MAX)return c->error=SE_TARGET;units=words-1;result=80;terminated=0;}
  if(units>UINT64_MAX/2-1||dst>UINT64_MAX-2*(units+1)||!se_ptr(c,dst,2*(units+1),1))return c->error?c->error:(c->error=SE_MEMORY);
  if(retp&&!se_ptr(c,retp,8,1))return c->error;if(!se_ptr(c,srcp,8,1))return c->error;
  for(uint64_t i=0;i<units;++i){unsigned ch=(unsigned)se_load(c,src+i,1);se_store(c,dst+2*i,ch,2);}
  se_store(c,dst+2*units,0,2);if(c->error)return c->error;written=units+1;
  se_store(c,srcp,terminated?0:src+units,8);if(c->error)return c->error;
 }
 if(retp){se_store(c,retp,written,8);if(c->error)return c->error;}
 c->r[0]=result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
