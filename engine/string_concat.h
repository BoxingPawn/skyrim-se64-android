/* Bounded release-mode narrow strcat_s success contract. Invalid-parameter
 * callbacks/error-mode semantics remain explicit stops; no Windows CRT oracle.
 * Capacity is the TOTAL destination size_t, not free space or a DWORD.
 */
#ifndef SE64_STRING_CONCAT_H
#define SE64_STRING_CONCAT_H
#include "crt.h"
static inline int se_strcat_s_import(SeCpu*c){
 uint64_t dest=se_winarg(c,0),capacity=se_winarg(c,1),source=se_winarg(c,2);
 if(c->error)return c->error;
 if(!dest||!source||!capacity)return c->error=SE_TARGET;
 uint8_t *out=se_ptr(c,dest,(size_t)capacity,1);if(!out)return c->error;
 size_t prefix=0;while(prefix<capacity&&out[prefix]){if(++c->steps>c->step_limit)return c->error=SE_STEPS;++prefix;}
 if(prefix==capacity)return c->error=SE_TARGET;
 size_t length=0;
 for(;;){
  if(++c->steps>c->step_limit)return c->error=SE_STEPS;
  uint64_t address=source+length;if(address<source)return c->error=SE_MEMORY;
  if(address>=dest&&address-dest<capacity)return c->error=SE_TARGET;
  unsigned byte=(unsigned)se_load(c,address,1);if(c->error)return c->error;
  if(!byte)break;
  if(length==capacity-prefix-1)return c->error=SE_TARGET;
  ++length;
 }
 for(size_t i=0;i<length;++i)out[prefix+i]=(uint8_t)se_load(c,source+i,1);
 out[prefix+length]=0;return se_crt_return(c,0);
}
#endif
