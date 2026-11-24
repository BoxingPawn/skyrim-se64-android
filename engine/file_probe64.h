/* Observed _access(path,0) existence query on owned exact-case folder roots.
 * Win32 mode2/4/6 read-only attributes, DOS errno, ACLs and general path/file
 * services remain open. This adapter never opens a file for writing.
 */
#ifndef SE64_FILE_PROBE64_H
#define SE64_FILE_PROBE64_H
#include "directory64.h"
static inline int se_access_exists_import(SeCpu*c,SeCrt*crt,const SeFolders64*folders){
 uint64_t path=se_winarg(c,0),mode=se_winarg(c,1);if(c->error)return c->error;
 if(!path||(uint32_t)mode||!crt)return c->error=SE_TARGET;
 char leaf[260];uint32_t error;int fd=se_folder_parent(c,folders,path,leaf,&error);if(c->error)return c->error;
 unsigned guest_errno=0;
 if(fd<0){if(error==3)guest_errno=2;else if(error==5)guest_errno=13;else return c->error=SE_TARGET;}
 else{struct stat entry;int result=fstatat(fd,leaf,&entry,AT_SYMLINK_NOFOLLOW);int native_error=errno;close(fd);
  if(!result){if(S_ISLNK(entry.st_mode))return c->error=SE_TARGET;return se_crt_return(c,0);}
  if(native_error==ENOENT||native_error==ENOTDIR)guest_errno=2;else if(native_error==EACCES||native_error==EPERM)guest_errno=13;else return c->error=SE_TARGET;
 }
 se_store(c,crt->base+CRT_ERRNO,guest_errno,4);if(c->error)return c->error;
 return se_crt_return(c,UINT32_MAX);
}
#endif
