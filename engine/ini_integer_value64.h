/* Ordinary decimal INI values: nonnegative DWORD or negative INT32, returned
 * as UINT. Hexadecimal, explicit '+', empty/nondecimal/overflow present
 * values remain explicit stops. Original generated preferences include -1.
 */
#ifndef SE64_INI_INTEGER_VALUE64_H
#define SE64_INI_INTEGER_VALUE64_H
#include "ini_string_value64.h"
static inline int se_ini_decimal_u32(const uint8_t*text,size_t length,uint32_t*result){
 if(!length)return -1;uint32_t value=0;for(size_t i=0;i<length;++i){if(text[i]<'0'||text[i]>'9')return -1;uint32_t digit=text[i]-'0';if(value>(UINT32_MAX-digit)/10)return -1;value=value*10+digit;}*result=value;return 0;
}
static inline int se_ini_decimal_integer32(const uint8_t*text,size_t length,uint32_t*result){
 if(length&&text[0]=='-'){
  uint32_t magnitude;
  if(se_ini_decimal_u32(text+1,length-1,&magnitude)||magnitude>UINT32_C(2147483648))return -1;
  *result=UINT32_C(0)-magnitude;return 0;
 }
 return se_ini_decimal_u32(text,length,result);
}
static inline int se_ini_int_a_import(SeCpu*c,const SeFolders64*folders){
 uint64_t section=se_winarg(c,0),key=se_winarg(c,1),fallback=se_winarg(c,2),filename=se_winarg(c,3);if(c->error)return c->error;
 uint8_t text[4096];size_t length;int found,present;if(se_ini_read_ascii_value(c,folders,section,key,filename,text,&length,&found,&present))return c->error;
 uint32_t result=(uint32_t)fallback;if(found&&se_ini_decimal_integer32(text,length,&result))return c->error=SE_TARGET;return se_crt_return(c,result);
}
#endif
