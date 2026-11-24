/* Independent memcmp contract, unsigned bytes/full64 size_t and pointers.
 * Return magnitude is this provider's first-byte difference; Windows/libc
 * implementations promise its sign, not an identical volatile register set.
 */
#ifndef SE64_MEMORY_COMPARE_H
#define SE64_MEMORY_COMPARE_H
#include "crt.h"
static inline int se_memcmp_import(SeCpu*c){
 uint64_t left=se_winarg(c,0),right=se_winarg(c,1),count=se_winarg(c,2);if(c->error)return c->error;
 int result=0;
 if(count){
  if(count>SIZE_MAX)return c->error=SE_MEMORY;
  const uint8_t*a=se_ptr(c,left,(size_t)count,0),*b=se_ptr(c,right,(size_t)count,0);if(!a||!b)return c->error;
  for(size_t i=0;i<(size_t)count;++i)if(a[i]!=b[i]){result=(int)a[i]-(int)b[i];break;}
 }
 return se_crt_return(c,(uint32_t)result);
}
#endif
