/* Native byte-string search, full64 guest addresses, no native pointer escape.
 * Strings must be NUL-terminated within one contiguous readable guest view;
 * the1MiB scan bound is a declared backend limit. No locale dependency.
 */
#ifndef SE64_STRING_SEARCH64_H
#define SE64_STRING_SEARCH64_H
#include "crt.h"
static inline const char*se_search_string(SeCpu*c,uint64_t address,size_t*length){
 if(!address){c->error=SE_MEMORY;return NULL;}
 for(size_t n=0;n<1048576;++n){
  if(address+n<address){c->error=SE_MEMORY;return NULL;}
  uint8_t ch=(uint8_t)se_load(c,address+n,1);if(c->error)return NULL;
  if(!ch){*length=n;return(const char*)se_ptr(c,address,n+1,0);}
 }
 c->error=SE_TARGET;return NULL;
}
static inline int se_strstr_import(SeCpu*c){
 uint64_t source=se_winarg(c,0),needle=se_winarg(c,1);if(c->error)return c->error;
 size_t source_length,needle_length;const char*h=se_search_string(c,source,&source_length);if(!h)return c->error;
 const char*n=se_search_string(c,needle,&needle_length);if(!n)return c->error;
 const char*found=strstr(h,n);uint64_t result=found?source+(size_t)(found-h):0;
 return se_crt_return(c,result);
}
static inline int se_strchr_import(SeCpu*c){
 uint64_t source=se_winarg(c,0);uint8_t character=(uint8_t)se_winarg(c,1);if(c->error)return c->error;
 size_t length;const char*h=se_search_string(c,source,&length);if(!h)return c->error;
 const char*found=strchr(h,character);return se_crt_return(c,found?source+(size_t)(found-h):0);
}
/* Bounded byte-array search, independent of NUL termination/string scan cap.
 * The requested range must occupy one readable guest view, as for memcmp. */
static inline int se_memchr_import(SeCpu*c){
 uint64_t source=se_winarg(c,0),count=se_winarg(c,2);uint8_t character=(uint8_t)se_winarg(c,1);if(c->error)return c->error;
 if(!count)return se_crt_return(c,0);
 if(count>SIZE_MAX)return c->error=SE_MEMORY;
 const uint8_t*data=se_ptr(c,source,(size_t)count,0);if(!data)return c->error;
 const uint8_t*found=memchr(data,character,(size_t)count);
 return se_crt_return(c,found?source+(size_t)(found-data):0);
}
#endif
