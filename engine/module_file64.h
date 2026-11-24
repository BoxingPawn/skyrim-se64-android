/* Logical path of the actually loaded guest process image, not the ELF
 * helper's path. Modern NUL-terminated truncation; no DLL loader/other module
 * namespace, zero-capacity/WinXP behavior or ANSI-codepage conversion claim.
 */
#ifndef SE64_MODULE_FILE64_H
#define SE64_MODULE_FILE64_H
#include "crt.h"
#include "win64.h"
typedef struct{uint64_t image_base;const char*filename;}SeModuleFile64;
static inline int se_module_filename_a_import(SeCpu*c,const SeModuleFile64*module){
 uint64_t handle=se_winarg(c,0),buffer=se_winarg(c,1),size=se_winarg(c,2);if(c->error)return c->error;uint32_t capacity=(uint32_t)size;
 if(!module||!module->image_base||!module->filename||!capacity||(handle&&handle!=module->image_base))return c->error=SE_TARGET;
 size_t length=strnlen(module->filename,1025);if(!length||length>1024)return c->error=SE_TARGET;for(size_t i=0;i<length;++i)if((unsigned char)module->filename[i]>127)return c->error=SE_TARGET;
 size_t copied=length<capacity?length:capacity-1;uint8_t*out=se_ptr(c,buffer,copied+1,1);if(!out)return c->error;memcpy(out,module->filename,copied);out[copied]=0;
 if(length>=capacity){se_win_error(c,122);if(c->error)return c->error;return se_crt_return(c,capacity);}
 return se_crt_return(c,(uint32_t)length);
}
#endif
