/* Declared guest process working directory in the mapped Windows namespace.
 * It is independent of the native helper's cwd. Query only; no SetCurrent-
 * Directory, native chdir, drive-relative paths or filesystem resolver here.
 */
#ifndef SE64_CURRENT_DIRECTORY64_H
#define SE64_CURRENT_DIRECTORY64_H
#include "crt.h"
typedef struct{const char*path;}SeCurrentDirectory64;
static inline int se_get_current_directory_a_import(SeCpu*c,const SeCurrentDirectory64*directory){
 uint64_t size=se_winarg(c,0),buffer=se_winarg(c,1);if(c->error)return c->error;uint32_t capacity=(uint32_t)size;
 if(!directory||!directory->path)return c->error=SE_TARGET;size_t length=strnlen(directory->path,1025);if(!length||length>1024)return c->error=SE_TARGET;for(size_t i=0;i<length;++i)if((unsigned char)directory->path[i]>127)return c->error=SE_TARGET;
 if(capacity<=length)return se_crt_return(c,length+1); /* required size includes NUL, including (0,NULL) query */
 uint8_t*out=se_ptr(c,buffer,length+1,1);if(!out)return c->error;memcpy(out,directory->path,length+1);return se_crt_return(c,length);
}
#endif
