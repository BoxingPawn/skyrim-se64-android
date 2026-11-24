/* Typed Win64 UCRT narrow<->wide converters in the "C" locale ASCII profile
 * used by mbstowcs_s64.h: each byte 1..0x7f maps to one UTF-16 unit and back.
 * mbstowcs(wchar_t*,const char*,count): count wide units limit, no NUL stored
 * when it does not fit, returns units written excluding the NUL, SIZE_MAX on
 * a byte >=0x80; NULL dst returns the required unit count. wcstombs_s and
 * wcsrtombs_s mirror mbstowcs_s/mbsrtowcs_s exactly (always terminated dst,
 * *ret includes the NUL, _TRUNCATE returns STRUNCATE 80, non-_TRUNCATE
 * overflow and non-ASCII units stop before any write). errno not modelled. */
#ifndef SE64_WCSTOMBS64_H
#define SE64_WCSTOMBS64_H
#include "runtime.h"
#include "abi.h"
#include "crt.h"
static inline int se_mbstowcs_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t dst=c->r[1],src=c->r[2],count=c->r[8];
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!src)return c->error=SE_TARGET;
 uint64_t n=0;
 for(;;){if(dst&&count!=UINT64_MAX&&n==count)break;if(src>UINT64_MAX-n)return c->error=SE_MEMORY;unsigned ch=(unsigned)se_load(c,src+n,1);if(c->error)return c->error;if(!ch)break;if(ch>=0x80)return c->error=SE_TARGET;++n;}
 if(!dst)return se_crt_return(c,n); /* required units, excluding the NUL */
 int terminated=(count==UINT64_MAX)||(n<count); /* count==0 writes nothing */
 uint64_t units=terminated?n:count; /* no terminator when the NUL does not fit */
 if(units>UINT64_MAX/2-(terminated?1u:0u))return c->error=SE_MEMORY;
 uint64_t span=terminated?2*(units+1):2*units;
 if(dst>UINT64_MAX-span||span<units||!se_ptr(c,dst,span,1))return c->error?c->error:(c->error=SE_MEMORY);
 for(uint64_t i=0;i<units;++i){unsigned ch=(unsigned)se_load(c,src+i,1);se_store(c,dst+2*i,ch,2);}
 if(terminated)se_store(c,dst+2*units,0,2);
 if(c->error)return c->error;
 return se_crt_return(c,units);
}
static inline int se_wcstombs_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t retp=c->r[1],dst=c->r[2],bytes=c->r[8],src=c->r[9],count=se_winarg(c,4);if(c->error)return c->error;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!src||(dst&&!bytes)||(!dst&&bytes))return c->error=SE_TARGET;
 uint64_t n=0;
 for(;;){if(dst&&count!=UINT64_MAX&&n==count)break;if(n>UINT64_MAX/2||src>UINT64_MAX-2*n)return c->error=SE_MEMORY;unsigned value=(unsigned)se_load(c,src+2*n,2);if(c->error)return c->error;if(!value)break;if(value>=0x80)return c->error=SE_TARGET;++n;}
 uint64_t written,result=0;
 if(!dst)written=n+1;
 else{
  uint64_t units=n;if(n+1>bytes){if(count!=UINT64_MAX)return c->error=SE_TARGET;units=bytes?bytes-1:0;result=80;}
  if(dst>UINT64_MAX-units-1||!se_ptr(c,dst,units+1,1))return c->error?c->error:(c->error=SE_MEMORY);
  if(retp&&!se_ptr(c,retp,8,1))return c->error;
  for(uint64_t i=0;i<units;++i){unsigned value=(unsigned)se_load(c,src+2*i,2);se_store(c,dst+i,value,1);}
  se_store(c,dst+units,0,1);if(c->error)return c->error;written=units+1;
 }
 if(retp){se_store(c,retp,written,8);if(c->error)return c->error;}
 c->r[0]=result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
static inline int se_wcsrtombs_s_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t retp=c->r[1],dst=c->r[2],bytes=c->r[8],srcp=c->r[9],count=se_winarg(c,4),ps=se_winarg(c,5);if(c->error)return c->error;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!srcp||(dst&&!bytes)||(!dst&&bytes))return c->error=SE_TARGET;
 uint64_t src=se_load(c,srcp,8);if(c->error)return c->error;if(!src)return c->error=SE_TARGET;
 if(ps){uint64_t state=se_load(c,ps,8);if(c->error)return c->error;if(state)return c->error=SE_TARGET;}
 uint64_t n=0;int terminated=0;
 for(;;){if(dst&&count!=UINT64_MAX&&n==count)break;if(n>UINT64_MAX/2||src>UINT64_MAX-2*n)return c->error=SE_MEMORY;unsigned value=(unsigned)se_load(c,src+2*n,2);if(c->error)return c->error;if(!value){terminated=1;break;}if(value>=0x80)return c->error=SE_TARGET;++n;}
 uint64_t written,result=0,units=n;
 if(!dst)written=n+1;
 else{
  if(n+1>bytes){if(count!=UINT64_MAX)return c->error=SE_TARGET;units=bytes?bytes-1:0;result=80;terminated=0;}
  if(dst>UINT64_MAX-units-1||!se_ptr(c,dst,units+1,1))return c->error?c->error:(c->error=SE_MEMORY);
  if(retp&&!se_ptr(c,retp,8,1))return c->error;if(!se_ptr(c,srcp,8,1))return c->error;
  for(uint64_t i=0;i<units;++i){unsigned value=(unsigned)se_load(c,src+2*i,2);se_store(c,dst+i,value,1);}
  se_store(c,dst+units,0,1);if(c->error)return c->error;written=units+1;
  se_store(c,srcp,terminated?0:src+2*units,8);if(c->error)return c->error;
 }
 if(retp){se_store(c,retp,written,8);if(c->error)return c->error;}
 c->r[0]=result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
