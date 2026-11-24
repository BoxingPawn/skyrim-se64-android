/* CopyFileA for declared ordinary read-only source assets -> owned folders.
 * Successful byte copying and pre-copy missing/existing errors only. No Win32
 * streams/security/attributes/timestamps/Unicode/share/partial-failure claim.
 */
#ifndef SE64_FILE_COPY64_H
#define SE64_FILE_COPY64_H
#include "directory64.h"
typedef struct{const char*guest_name,*native_path;}SeSourceFile64;
typedef struct{const SeSourceFile64*sources;size_t count;const SeFolders64*folders;}SeFileCopy64;
static inline int se_copy_file_a_import(SeCpu*c,const SeFileCopy64*state){
 uint64_t source=se_winarg(c,0),dest=se_winarg(c,1),fail=se_winarg(c,2);if(c->error)return c->error;
 if(!source||!dest||!state||!state->sources)return c->error=SE_TARGET;
 char name[260];size_t n=0;for(;n<sizeof(name);++n){uint64_t a=source+n;if(a<source)return c->error=SE_MEMORY;name[n]=(char)se_load(c,a,1);if(c->error)return c->error;if(!name[n])break;}
 if(n==sizeof(name))return c->error=SE_TARGET;
 const SeSourceFile64*mapping=NULL;for(size_t i=0;i<state->count;++i)if(state->sources[i].guest_name&&!strcmp(name,state->sources[i].guest_name)){if(mapping)return c->error=SE_TARGET;mapping=state->sources+i;}
 if(!mapping||!mapping->native_path)return c->error=SE_TARGET;
 int input=open(mapping->native_path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
 if(input<0){if(errno!=ENOENT)return c->error=SE_TARGET;se_win_error(c,2);return c->error?c->error:se_crt_return(c,0);}
 struct stat original;if(fstat(input,&original)||!S_ISREG(original.st_mode)||original.st_size<0){close(input);return c->error=SE_TARGET;}
 char leaf[260];uint32_t error;int parent=se_folder_parent(c,state->folders,dest,leaf,&error);
 if(c->error){close(input);return c->error;}
 if(parent<0){close(input);se_win_error(c,error);return c->error?c->error:se_crt_return(c,0);}
 struct stat existing;int present=!fstatat(parent,leaf,&existing,AT_SYMLINK_NOFOLLOW);
 if(present&&(S_ISLNK(existing.st_mode)||(existing.st_dev==original.st_dev&&existing.st_ino==original.st_ino))){close(parent);close(input);return c->error=SE_TARGET;}
 int output=openat(parent,leaf,O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW|((uint32_t)fail?O_EXCL:O_TRUNC),0600);int native_error=errno;close(parent);
 if(output<0){close(input);if(native_error==EEXIST)error=80;else if(native_error==ENOENT||native_error==ENOTDIR)error=3;else if(native_error==EISDIR||native_error==EACCES||native_error==EPERM)error=5;else return c->error=SE_TARGET;se_win_error(c,error);return c->error?c->error:se_crt_return(c,0);}
 uint8_t bytes[4096];uint64_t copied=0;int failed=0;
 for(;;){ssize_t count=read(input,bytes,sizeof(bytes));if(count<0){if(errno==EINTR)continue;failed=1;break;}if(!count)break;if((uint64_t)count>UINT64_MAX-copied){failed=1;break;}copied+=(uint64_t)count;
  for(ssize_t offset=0;offset<count;){ssize_t written=write(output,bytes+offset,(size_t)(count-offset));if(written<0&&errno==EINTR)continue;if(written<=0){failed=1;break;}offset+=written;}if(failed)break;
 }
 int output_close=close(output),input_close=close(input);if(failed||output_close||input_close||copied!=(uint64_t)original.st_size)return c->error=SE_TARGET;
 return se_crt_return(c,1);
}
#endif
