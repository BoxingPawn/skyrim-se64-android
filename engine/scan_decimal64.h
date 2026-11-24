/* Observed secure __stdio_common_vsscanf options3 / single percent-d or percent-u.
 * Full64 guest arguments, signed32/unsigned32 result, ASCII/C locale, SIZE_MAX count.
 * Streaming scan: no arbitrary source-length cap. Overflow/other formats/
 * locales/counts stop; no general UCRT claim. */
#ifndef SE64_SCAN_DECIMAL64_H
#define SE64_SCAN_DECIMAL64_H
#include "crt.h"
static inline int se_scan_integer_digit64(unsigned ch){
 if(ch>='0'&&ch<='9')return (int)ch-'0';if(ch>='a'&&ch<='f')return (int)ch-'a'+10;if(ch>='A'&&ch<='F')return (int)ch-'A'+10;return -1;
}
static inline int se_scan_integer_import64(SeCpu*c,unsigned radix){
 if(c->error)return c->error;
 uint64_t options=se_winarg(c,0),source=se_winarg(c,1),count=se_winarg(c,2),format=se_winarg(c,3),locale=se_winarg(c,4),arguments=se_winarg(c,5);if(c->error)return c->error;
 if(options!=3||count!=UINT64_MAX||locale||!source||!format||!arguments)return c->error=SE_TARGET;
 unsigned conversion=(unsigned)se_load(c,format+1,1);
 if(se_load(c,format,1)!='%'||(radix==10?(conversion!='d'&&conversion!='u'):conversion!='x')||se_load(c,format+2,1)||c->error)return c->error?c->error:(c->error=SE_TARGET);
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 unsigned ch=(unsigned)se_load(c,source,1);if(c->error)return c->error;
#define SE_SCAN_INTEGER_NEXT64() do{if(source==UINT64_MAX)return c->error=SE_MEMORY;++source;ch=(unsigned)se_load(c,source,1);if(c->error)return c->error;}while(0)
 while(ch==' '||(ch>=9&&ch<=13))SE_SCAN_INTEGER_NEXT64();
 if(!ch){c->r[0]=UINT32_MAX;c->rip=ret;c->r[4]+=8;return SE_OK;}
 int negative=0;if(ch=='+'||ch=='-'){negative=ch=='-';SE_SCAN_INTEGER_NEXT64();if(radix==16&&!ch)return c->error=SE_TARGET;}
 if(radix==16&&ch=='0'){
  if(source==UINT64_MAX)return c->error=SE_MEMORY;
  unsigned next=(unsigned)se_load(c,source+1,1);if(c->error)return c->error;
  if(next=='x'||next=='X'){SE_SCAN_INTEGER_NEXT64();SE_SCAN_INTEGER_NEXT64();if(se_scan_integer_digit64(ch)<0)return c->error=SE_TARGET;}
 }
 uint32_t value=0;unsigned digits=0;uint32_t maximum=conversion!='d'?UINT32_MAX:(negative?UINT32_C(2147483648):UINT32_C(2147483647));int digit;
 while((digit=se_scan_integer_digit64(ch))>=0&&(unsigned)digit<radix){if(value>(maximum-(unsigned)digit)/radix)return c->error=SE_TARGET;value=value*radix+(unsigned)digit;digits=1;SE_SCAN_INTEGER_NEXT64();}
 if(!digits){c->r[0]=0;c->rip=ret;c->r[4]+=8;return SE_OK;}
 if(negative)value=UINT32_C(0)-value;
 uint64_t destination=se_load(c,arguments,8);if(c->error)return c->error;if(!destination)return c->error=SE_TARGET;
 if(!se_ptr(c,destination,4,1))return c->error;
 se_store(c,destination,value,4);if(c->error)return c->error;
 c->r[0]=1;c->rip=ret;c->r[4]+=8;return SE_OK;
#undef SE_SCAN_INTEGER_NEXT64
}
static inline int se_scan_decimal_import(SeCpu*c){return se_scan_integer_import64(c,10);}
#endif
