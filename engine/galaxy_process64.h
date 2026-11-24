/* Typed route helper for the Galaxy64.dll ?ProcessData@api@galaxy@@YAXXZ
 * import (thunk 0x7001001060) before any Init: the shipped DLL checks its
 * initialized flag first and only records an InvalidState error for GetError,
 * then returns. Declared profile: no effect, VOID return; GetError/Init and
 * every other Galaxy export still stop. The diagnostic is emitted for the
 * first four calls through the caller-owned counter, exactly as the previous
 * inline glue did (post-increment compare). */
#ifndef SE64_GALAXY_PROCESS64_H
#define SE64_GALAXY_PROCESS64_H
#include "crt.h"
static inline int se_galaxy_process_data64(SeCpu*c,unsigned*ticks,int armed,uint64_t target){
 if(!armed||!se_ptr(c,c->r[4],8,0)){c->rip=target;return c->error?c->error:(c->error=SE_TARGET);}
 if((*ticks)++<4)fprintf(stderr,"original_Galaxy_ProcessData uninitialized_sdk_profile=1 calls=%u\n",*ticks);
 return se_crt_return(c,c->r[0]);
}
#endif
