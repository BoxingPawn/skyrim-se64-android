/* Main CRT calloc over the existing process heap. Two Win64 SIZE_T factors;
 * overflow/OOM use existing ENOMEM/new-mode behavior. Zero product uses the
 * existing unique one-byte allocation policy. Native storage is fully zeroed. */
#ifndef SE64_CALLOC64_H
#define SE64_CALLOC64_H
#include "heap64.h"
static inline int se_heap_calloc_import64(SeCpu*c,SeCrt*crt,SeHeap*h){
 if(c->error)return c->error;
 if(!crt||!h||!crt->base||crt->base>UINT64_MAX-CRT_NEW_MODE-4)return c->error=SE_TARGET;
 uint64_t count=se_winarg(c,0),size=se_winarg(c,1),ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!se_ptr(c,crt->base+CRT_ERRNO,4,1)||!se_ptr(c,crt->base+CRT_NEW_MODE,4,0))return c->error;
 uint64_t result;
 if(size&&count>UINT64_MAX/size)result=se_heap_oom(c,crt);
 else result=se_heap_malloc(c,crt,h,count*size);
 if(c->error)return c->error;
 c->r[0]=result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
