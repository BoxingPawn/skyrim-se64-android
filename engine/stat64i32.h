/* Observed UCRT _stat64i32 existence/metadata query on owned exact-case
 * readonly folder roots, reusing GetFileAttributesExA path mapping and its
 * declared attribute profile. Layout: dev@0 ino@4 mode@6 nlink@8 uid@10
 * gid@12 rdev@16 size(long)@20 atime@24 mtime@32 ctime@40 (48 bytes).
 * UCRT rules: dev/rdev=drive index of the (cwd-joined) path, ino/uid/gid 0,
 * nlink1, mode IFREG|read|write-unless-READONLY|exec for .exe/.cmd/.bat/.com
 * (directories IFDIR|exec), owner bits replicated; times are UTC seconds
 * (declared UTC timezone profile), unavailable creation time -> -1.
 * Failures (missing file, >LONG_MAX size) need per-thread errno and stop. */
#ifndef SE64_STAT64I32_H
#define SE64_STAT64I32_H
#include "file_attributes64.h"
#include <strings.h>
static inline int se_stat64i32_import(SeCpu*c,const SeFileAttributes64*state){
 uint64_t guest=se_winarg(c,0),out=se_winarg(c,1);if(c->error)return c->error;
 if(!state||!state->folders||!guest)return c->error=SE_TARGET;
 char path[260];size_t n;
 for(n=0;n<sizeof(path);++n){if(guest+n<guest)return c->error=SE_MEMORY;path[n]=(char)se_load(c,guest+n,1);if(c->error)return c->error;if(!path[n])break;}
 if(!n||n==sizeof(path))return c->error=SE_TARGET;
 if(!(n>=3&&path[1]==':'&&path[2]=='\\')){
  const char*cwd=state->guest_cwd;size_t k=cwd?strnlen(cwd,260):260;
  if(k<3||k>=260||cwd[1]!=':'||cwd[2]!='\\'||cwd[k-1]=='\\'||path[0]=='\\'||strchr(path,':')||n+1>=260-k)return c->error=SE_TARGET;
  memmove(path+k+1,path,n+1);memcpy(path,cwd,k);path[k]='\\';n+=k+1;
 }
 unsigned drive=(unsigned)(path[0]&~0x20)-'A';if(drive>25)return c->error=SE_TARGET;
 char leaf[260];uint32_t error;int fd=se_folder_parent_path(c,state->folders,path,leaf,&error);if(c->error)return c->error;
 if(fd<0)return c->error=SE_TARGET;
 struct stat entry;int result=fstatat(fd,leaf,&entry,AT_SYMLINK_NOFOLLOW);close(fd);
 if(result||(!S_ISREG(entry.st_mode)&&!S_ISDIR(entry.st_mode))||entry.st_size<0||entry.st_size>INT32_MAX)return c->error=SE_TARGET;
 uint32_t mode;
 if(S_ISDIR(entry.st_mode))mode=0x4000|0x0100|0x0040|0x0080;
 else{
  mode=0x8000|0x0100;if(entry.st_mode&0222)mode|=0x0080;
  const char*dot=strrchr(path,'.');
  if(dot&&(!strcasecmp(dot,".exe")||!strcasecmp(dot,".cmd")||!strcasecmp(dot,".bat")||!strcasecmp(dot,".com")))mode|=0x0040;
 }
 mode|=(mode&0700)>>3;mode|=(mode&0700)>>6;
 if(!se_ptr(c,out,48,1))return c->error;
 uint64_t size=S_ISREG(entry.st_mode)?(uint64_t)entry.st_size:0;
 se_store(c,out,drive,4);se_store(c,out+4,0,2);se_store(c,out+6,mode,2);se_store(c,out+8,1,2);se_store(c,out+10,0,2);se_store(c,out+12,0,2);
 se_store(c,out+16,drive,4);se_store(c,out+20,size,4);
 se_store(c,out+24,(uint64_t)(int64_t)entry.st_atim.tv_sec,8);se_store(c,out+32,(uint64_t)(int64_t)entry.st_mtim.tv_sec,8);se_store(c,out+40,UINT64_MAX,8);
 return c->error?c->error:se_crt_return(c,0);
}
#endif
