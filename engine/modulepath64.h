/* KERNEL32 module name and CRT current directory for the declared single-module
 * image. GetModuleFileNameW(NULL,...) returns the fixed guest module path
 * "Z:\SE64\Game\SkyrimSE.exe" with the documented truncation contract (return
 * nSize, ERROR_INSUFFICIENT_BUFFER 122, no terminator when it does not fit).
 * Non-NULL module handles stop. _getcwd returns the declared logical cwd as an
 * ASCII string; the NULL-buffer form allocates from the guest CRT pool.
 * round21:se64-glm-k32res
 */
#ifndef SE64_MODULEPATH64_H
#define SE64_MODULEPATH64_H
#include "crt.h"
typedef struct{const char*logical_cwd;}SeModulePath64;
static inline const char*se_module_path64(void){return "Z:\\SE64\\Game\\SkyrimSE.exe";}
static inline int se_get_module_file_name_w_import(SeCpu*c,const SeModulePath64*state){
 uint64_t module=se_winarg(c,0),buffer=se_winarg(c,1);uint32_t size=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
 (void)state;
 const char*path=se_module_path64();
 if(module||!buffer)return c->error=SE_TARGET;
 if(!size){se_win_error(c,122);return c->error?c->error:se_crt_return(c,0);}
 size_t length=strlen(path);
 if(!se_ptr(c,buffer,(size_t)size*2,1))return c->error;
 if(size<length+1){ /* truncated: exactly nSize characters, no terminator, return nSize */
  for(size_t i=0;i<size;++i){if(buffer+i*2<buffer)return c->error=SE_MEMORY;se_store(c,buffer+i*2,(uint16_t)(unsigned char)path[i],2);if(c->error)return c->error;}
  se_win_error(c,122);return c->error?c->error:se_crt_return(c,size);
 }
 for(size_t i=0;i<=length;++i){if(buffer+i*2<buffer)return c->error=SE_MEMORY;se_store(c,buffer+i*2,(uint16_t)(unsigned char)path[i],2);if(c->error)return c->error;}
 return se_crt_return(c,(uint32_t)length); /* characters without the terminator */
}
static inline int se_getcwd_import(SeCpu*c,SeCrt*crt,const SeModulePath64*state){
 uint64_t buffer=se_winarg(c,0);int32_t maximum=(int32_t)(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!crt||!state||!state->logical_cwd||maximum<=0)return c->error=SE_TARGET;
 size_t length=strlen(state->logical_cwd);
 if(buffer){
  if(!se_ptr(c,buffer,(size_t)maximum,1))return c->error;
  if((size_t)maximum<length+1){se_store(c,crt->base+CRT_ERRNO,34,4);return c->error?c->error:se_crt_return(c,0);} /* ERANGE */
  for(size_t i=0;i<=length;++i){if(buffer+i<buffer)return c->error=SE_MEMORY;se_store(c,buffer+i,(uint8_t)state->logical_cwd[i],1);if(c->error)return c->error;}
  return se_crt_return(c,buffer);
 }
 uint64_t address=se_crt_alloc(c,crt,length+1);if(c->error)return c->error; /* buffer NULL: allocate from the CRT pool */
 for(size_t i=0;i<=length;++i)se_store(c,address+i,(uint8_t)state->logical_cwd[i],1);
 return c->error?c->error:se_crt_return(c,address);
}
#endif
