/* Bounded empty-native-registry profile for an explicitly declared absent
 * HKLM subkey. No Windows hive is queried, created or modified. This is not a
 * general registry or a Windows-DLL oracle. Other keys/modes remain stops.
 */
#ifndef SE64_REGISTRY_ABSENT64_H
#define SE64_REGISTRY_ABSENT64_H
#include "crt.h"
static inline int se_reg_open_absent_hklm_a_import(SeCpu*c,const char*missing_subkey){
 uint64_t root=se_winarg(c,0),name=se_winarg(c,1),options=se_winarg(c,2),access=se_winarg(c,3),out=se_winarg(c,4);if(c->error)return c->error;
 if(root!=UINT64_C(0xffffffff80000002)||(uint32_t)options||(uint32_t)access!=0xf003f||!name||!out||!missing_subkey||!missing_subkey[0])return c->error=SE_TARGET;
 if(!se_ptr(c,out,8,1))return c->error;
 for(unsigned i=0;i<256;++i){
  if(name+i<name)return c->error=SE_MEMORY;uint8_t actual=(uint8_t)se_load(c,name+i,1),wanted=(uint8_t)missing_subkey[i];if(c->error)return c->error;
  uint8_t a=actual>='A'&&actual<='Z'?actual+32:actual,b=wanted>='A'&&wanted<='Z'?wanted+32:wanted;
  if(a!=b)return c->error=SE_TARGET;if(!actual){se_store(c,out,0,8);return c->error?c->error:se_crt_return(c,2);}
 }
 return c->error=SE_TARGET;
}
#endif
