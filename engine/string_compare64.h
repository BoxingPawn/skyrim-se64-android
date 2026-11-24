/* Bounded native guest byte comparison. Return the unsigned first-byte
 * difference as a32-bit int. C strcmp guarantees the sign; no Windows UCRT
 * DLL replay is claimed. No locale or native pointer escapes.
 */
#ifndef SE64_STRING_COMPARE64_H
#define SE64_STRING_COMPARE64_H
#include "string_search64.h"
static inline int se_strcmp_import(SeCpu*c){
 uint64_t left=se_winarg(c,0),right=se_winarg(c,1);if(c->error)return c->error;
 size_t left_length,right_length;const unsigned char*a=(const unsigned char*)se_search_string(c,left,&left_length);if(!a)return c->error;const unsigned char*b=(const unsigned char*)se_search_string(c,right,&right_length);if(!b)return c->error;
 size_t i=0;while(a[i]&&a[i]==b[i])++i;int result=(int)a[i]-(int)b[i];return se_crt_return(c,(uint32_t)result);
}
#endif
