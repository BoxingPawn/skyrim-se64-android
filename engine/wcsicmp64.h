/* Typed Win64 _wcsicmp in the established C-locale profile.
 * Windows wchar_t is16-bit. With the C locale the UCRT uses __ascii_wcsicmp:
 * fold only 'A'..'Z', stop at the first difference or NUL, return f-l as int.
 * NULL arguments would invoke the invalid-parameter handler: stop instead.
 * Other locales are not modelled. Inputs are scanned before any commit, so a
 * fault leaves CPU state unchanged except error. */
#ifndef SE64_WCSICMP64_H
#define SE64_WCSICMP64_H
#include "runtime.h"
static inline uint16_t se_wcsicmp64_fold(uint16_t v){return v>='A'&&v<='Z'?(uint16_t)(v+('a'-'A')):v;}
static inline int se_wcsicmp_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t a=c->r[1],b=c->r[2];
 if(!a||!b)return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 int f,l;uint64_t n=0;
 do{
  if(n>UINT64_MAX/2||a>UINT64_MAX-2*n||b>UINT64_MAX-2*n)return c->error=SE_MEMORY;
  uint16_t x=(uint16_t)se_load(c,a+2*n,2);if(c->error)return c->error;
  uint16_t y=(uint16_t)se_load(c,b+2*n,2);if(c->error)return c->error;
  f=se_wcsicmp64_fold(x);l=se_wcsicmp64_fold(y);++n;
 }while(f&&f==l);
 c->r[0]=(uint32_t)(f-l);c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
