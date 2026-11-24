/* _strlwr_s for valid terminated ASCII/C-locale buffers, full64 size_t/pointer.
 * Invalid-parameter-handler execution and multibyte locales remain stops.
 * The1MiB scan bound is this provider's declared runtime limit.
 */
#ifndef SE64_STRING_LOWER64_H
#define SE64_STRING_LOWER64_H
#include "crt.h"
static inline int se_strlwr_s_import(SeCpu*c){
 uint64_t pointer=se_winarg(c,0),capacity=se_winarg(c,1);if(c->error)return c->error;
 if(!pointer||!capacity)return c->error=SE_TARGET;
 size_t length;for(length=0;length<1048576&&length<capacity;++length){
  if(pointer+length<pointer)return c->error=SE_MEMORY;uint64_t ch=se_load(c,pointer+length,1);if(c->error)return c->error;
  if(ch>=128)return c->error=SE_TARGET;if(!ch)break;
 }
 if(length==1048576||length==capacity)return c->error=SE_TARGET;
 uint8_t*data=se_ptr(c,pointer,length+1,1);if(!data)return c->error;
 for(size_t i=0;i<length;++i)if(data[i]>='A'&&data[i]<='Z')data[i]+=32;
 return se_crt_return(c,0);
}
#endif
