/* UCRT _access(path, mode) over the GetFileAttributesExA path mapping and its
 * declared attribute profile. Modes 0/2/4/6 only (others reach the invalid
 * parameter handler: explicit stop). Missing file/path -> -1, errno ENOENT,
 * LastError of the failed attribute query; write probe of a READONLY regular
 * file -> -1, errno EACCES (directories pass, like UCRT). Success leaves
 * errno and LastError untouched. errno goes to the caller-selected CRT cell. */
#ifndef SE64_ACCESS64_H
#define SE64_ACCESS64_H
#include "file_attributes64.h"
#include "crt.h"
static inline int se_access_import64(SeCpu*c,const SeFileAttributes64*state,const SeCrt*errno_crt){
 uint64_t guest=se_winarg(c,0),mode=se_winarg(c,1);if(c->error)return c->error;
 if(!state||!state->folders||!errno_crt||!guest||((uint32_t)mode&~6u))return c->error=SE_TARGET;
 struct stat entry;uint32_t win_error=0;int found=se_file_attributes_stat(c,state,guest,&entry,&win_error);if(c->error)return c->error;
 uint32_t error=0;
 if(!found){
  if(win_error!=2&&win_error!=3&&win_error!=123)return c->error=SE_TARGET;
  se_win_error(c,win_error);error=2;
 }else if(((uint32_t)mode&2)&&S_ISREG(entry.st_mode)&&!(entry.st_mode&0222))error=13;
 if(c->error)return c->error;
 if(error){se_store(c,errno_crt->base+CRT_ERRNO,error,4);if(c->error)return c->error;return se_crt_return(c,UINT32_MAX);}
 return se_crt_return(c,0);
}
#endif
