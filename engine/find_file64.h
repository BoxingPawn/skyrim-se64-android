/* FindFirstFileA/FindNextFileA/FindClose over the declared read-only mapped
 * roots (same SeFolders64 resolution as CreateFileA). Profile: the directory
 * snapshot is taken at FindFirstFileA; leaf patterns may use '*' only ('?' and
 * other DOS wildcards stop); Win32 "*.*" means "*", a '*' followed by '.' is
 * DOS_STAR (it never consumes the name's final '.'); ASCII case-insensitive.
 * Order is NTFS-like: "." and ".." first (non-drive-root directories), then by
 * uppercase ordinal. No 8.3 alternate names (cAlternateFileName empty; volumes
 * with 8dot3 names can match differently). Attributes/times follow the existing
 * GetFileAttributesEx profile (DIRECTORY, NORMAL or READONLY; creation 0).
 * Non-ASCII names and >259-byte names stop. Search/snapshot metadata grows
 * with actual native allocation failure reported separately. Errors: missing directory 3, no match 2, end 18, bad handle 6. */
#ifndef SE64_FIND_FILE64_H
#define SE64_FIND_FILE64_H
#include "file_attributes64.h"
#include "save_scope64.h"
#include <stdlib.h>
#include <dirent.h>
#include <pthread.h>
enum{SE_FIND64_MAX=16,SE_FIND64_ENTRIES=4096};
#define SE_FIND64_BASE UINT64_C(0x7a00000000)
typedef struct{char name[260];uint32_t attributes;uint64_t access,write,size;}SeFindEntry64;
typedef struct{uint64_t token;SeFindEntry64*entries;size_t count,next;}SeFindSearch64;
typedef struct{const SeFolders64*folders;const char*guest_cwd;pthread_mutex_t gate;SeFindSearch64*searches;size_t capacity;uint64_t sequence;}SeFind64;
static inline int se_find64_setup(SeFind64*s,const SeFolders64*folders,const char*guest_cwd){if(!s||!folders)return -1;memset(s,0,sizeof(*s));s->folders=folders;s->guest_cwd=guest_cwd;return pthread_mutex_init(&s->gate,NULL);}
/* Owner-phase teardown after all callers quiesce. */
static inline void se_find64_destroy(SeFind64*s){
 for(size_t i=0;i<s->capacity;++i)free(s->searches[i].entries);free(s->searches);s->searches=NULL;s->capacity=0;pthread_mutex_destroy(&s->gate);
}
static inline int se_find64_upper(int ch){return ch>='a'&&ch<='z'?ch-32:ch;}
/* Pattern match: '*' any run; a '*' directly followed by '.' is DOS_STAR. */
static inline int se_find64_match(const char*p,const char*n,const char*last_dot){
 if(!*p)return !*n;
 if(*p=='*'&&p[1]=='.'){ /* DOS_STAR extends exactly to the name's final '.', or to its end when none lies ahead */
  return se_find64_match(p+1,last_dot&&n<=last_dot?last_dot:n+strlen(n),last_dot);}
 if(*p=='*'){for(const char*k=n;;++k){if(se_find64_match(p+1,k,last_dot))return 1;if(!*k)return 0;}}
 if(!*n||se_find64_upper((unsigned char)*p)!=se_find64_upper((unsigned char)*n))return 0;
 return se_find64_match(p+1,n+1,last_dot);
}
static inline int se_find64_name_match(const char*pattern,const char*name){
 if(!strcmp(pattern,"*.*")||!strcmp(pattern,"*"))return 1;return se_find64_match(pattern,name,strrchr(name,'.'));
}
static inline int se_find64_order(const void*a,const void*b){
 const char*x=((const SeFindEntry64*)a)->name,*y=((const SeFindEntry64*)b)->name;
 int dx=!strcmp(x,".")?0:!strcmp(x,"..")?1:2,dy=!strcmp(y,".")?0:!strcmp(y,"..")?1:2;if(dx!=dy)return dx-dy;
 for(;;++x,++y){int u=se_find64_upper((unsigned char)*x),v=se_find64_upper((unsigned char)*y);if(u!=v)return u-v;if(!u)return 0;}
}
static inline int se_find64_fill(SeCpu*c,uint64_t out,const SeFindEntry64*e){
 if(!se_ptr(c,out,320,1))return c->error;size_t n=strlen(e->name);
 se_store(c,out,e->attributes,4);se_store(c,out+4,0,8);se_store(c,out+12,e->access,8);se_store(c,out+20,e->write,8);
 se_store(c,out+28,(uint32_t)(e->size>>32),4);se_store(c,out+32,(uint32_t)e->size,4);se_store(c,out+36,0,4);se_store(c,out+40,0,4);
 for(size_t i=0;i<=n;++i)se_store(c,out+44+i,(uint8_t)e->name[i],1);se_store(c,out+304,0,1);return c->error;
}
static inline int se_find64_entry(int fd,const char*name,SeFindEntry64*e){
 struct stat st;if(fstatat(fd,name,&st,AT_SYMLINK_NOFOLLOW))return 0;if(!S_ISREG(st.st_mode)&&!S_ISDIR(st.st_mode))return 0;
 if(!se_filetime_posix(st.st_atim.tv_sec,st.st_atim.tv_nsec,&e->access)||!se_filetime_posix(st.st_mtim.tv_sec,st.st_mtim.tv_nsec,&e->write)||st.st_size<0)return 0;
 e->size=S_ISREG(st.st_mode)?(uint64_t)st.st_size:0;e->attributes=se_file_attributes_word(&st);
 memcpy(e->name,name,strlen(name)+1);return 1;
}
static inline int se_find_first_file_a_import(SeCpu*c,SeFind64*s){
 uint64_t guest=se_winarg(c,0),out=se_winarg(c,1);if(c->error)return c->error;if(!s||!guest||!out)return c->error=SE_TARGET;
 char path[260];size_t n;for(n=0;n<sizeof path;++n){if(guest+n<guest)return c->error=SE_MEMORY;path[n]=(char)se_load(c,guest+n,1);if(c->error)return c->error;if(!path[n])break;}
 if(!n||n==sizeof path)return c->error=SE_TARGET;
 for(size_t i=0;i<n;++i)if(path[i]=='/')path[i]='\\';
 /* Relative paths join the declared logical cwd (same rule as GetFileAttributesEx). */
 if(!(n>=3&&path[1]==':'&&path[2]=='\\')){
  const char*cwd=s->guest_cwd;size_t k=cwd?strnlen(cwd,260):260;
  if(k<3||k>=260||cwd[1]!=':'||cwd[2]!='\\'||cwd[k-1]=='\\'||path[0]=='\\'||strchr(path,':')||n+1>=260-k)return c->error=SE_TARGET;
  memmove(path+k+1,path,n+1);memcpy(path,cwd,k);path[k]='\\';n+=k+1;
 }
 /* Win32 normalization collapses repeated separators after the drive root. */
 {size_t w=3;for(size_t i=3;i<=n;++i){if(path[i]=='\\'&&path[w-1]=='\\')continue;path[w++]=path[i];}n=w-1;}
 char*cut=strrchr(path,'\\');if(!cut)return c->error=SE_TARGET;
 if(!cut[1]){ /* Trailing separator: Win32 fails, ERROR_FILE_NOT_FOUND for an existing directory, else PATH_NOT_FOUND (declared profile) */
  if(cut==path+2)return c->error=SE_TARGET;*cut=0;char leaf0[260];uint32_t error0;int p0=se_folder_parent_path(c,s->folders,path,leaf0,&error0);if(c->error)return c->error;
  uint32_t code=3;if(p0>=0){struct stat st;if(!fstatat(p0,leaf0,&st,AT_SYMLINK_NOFOLLOW)&&S_ISDIR(st.st_mode))code=2;close(p0);}
  se_win_error(c,code);return c->error?c->error:se_crt_return(c,UINT64_MAX);
 }
 /* Save-path enumeration policy: patterns inside the declared Skyrim profile must be the exact Saves\\*.ess form. */
 if(se_save_scope_route64(c,path,SE_SAVE_PATH_FIND_ESS))return c->error;
 char pattern[260];memcpy(pattern,cut+1,strlen(cut+1)+1);
 for(const char*q=pattern;*q;++q){unsigned ch=(unsigned char)*q;if(ch=='?'||ch=='<'||ch=='>'||ch=='"'||ch<32||ch>126)return c->error=SE_TARGET;}
 int drive_root=cut==path+2&&path[1]==':';if(drive_root)cut[1]=0;else*cut=0;
 char leaf[260];uint32_t error;
 /* Mods overlay (armed only): resolve the ORIGINAL directory (overlay bypassed) and record its
  * Data-relative path; the overlay counterpart is merged below. Unarmed: identical to before. */
 int overlay_armed=__atomic_load_n(&se_data_overlay64.armed,__ATOMIC_ACQUIRE);char overlay_rel[260];int overlay_eligible=0;
 if(overlay_armed){se_data_overlay64_seen.bypass=1;se_data_overlay64_seen.eligible=0;}
 int parent=se_folder_parent_path(c,s->folders,path,leaf,&error);
 if(overlay_armed){se_data_overlay64_seen.bypass=0;overlay_eligible=se_data_overlay64_seen.eligible;memcpy(overlay_rel,se_data_overlay64_seen.rel,sizeof overlay_rel);}
 if(c->error)return c->error;
 int overlay_fd=overlay_eligible?se_data_overlay64_open_dir(c,s->folders,overlay_rel):-1;
 int fd=-1,fd_is_overlay=0;
 if(parent<0){if(overlay_fd<0){se_win_error(c,error==2?3:error);return c->error?c->error:se_crt_return(c,UINT64_MAX);}}
 else{fd=openat(parent,leaf,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);int failure=errno;close(parent);
  if(fd<0&&!(overlay_fd>=0&&(failure==ENOENT||failure==ENOTDIR))){if(overlay_fd>=0)close(overlay_fd);error=(failure==ENOENT||failure==ENOTDIR)?3:se_directory_error(failure);if(!error)return c->error=SE_TARGET;se_win_error(c,error);return c->error?c->error:se_crt_return(c,UINT64_MAX);}}
 if(fd<0){fd=overlay_fd;overlay_fd=-1;fd_is_overlay=1;} /* overlay-only directory */
 int scan=openat(fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);DIR*d=scan<0?NULL:fdopendir(scan);if(!d){if(scan>=0)close(scan);close(fd);if(overlay_fd>=0)close(overlay_fd);return c->error=SE_TARGET;}
 size_t capacity=SE_FIND64_ENTRIES;SeFindEntry64*list=calloc(capacity,sizeof*list);if(!list){closedir(d);close(fd);if(overlay_fd>=0)close(overlay_fd);se_win_error(c,8);return c->error?c->error:se_crt_return(c,UINT64_MAX);}
 size_t count=0;int bad=0,oom=0;struct dirent*de;errno=0;
 while((de=readdir(d))){const char*nm=de->d_name;size_t L=strlen(nm);
  if(drive_root&&(!strcmp(nm,".")||!strcmp(nm,"..")))continue;
  int non_ascii=0;for(size_t i=0;i<L;++i)if((unsigned char)nm[i]<32||(unsigned char)nm[i]>126){non_ascii=1;break;}
  if(non_ascii||L>=260){if(fd_is_overlay)continue;bad=1;break;}
  if(!se_find64_name_match(pattern,nm))continue;
  if(count==capacity){
   if(capacity>SIZE_MAX/2/sizeof(*list)){oom=1;break;}
   size_t next=capacity*2;int saved_errno=errno;SeFindEntry64*grown=realloc(list,next*sizeof(*list));
   if(!grown){oom=1;break;}list=grown;capacity=next;errno=saved_errno;
  }
  if(!se_find64_entry(fd,nm,&list[count])){if(fd_is_overlay)continue;bad=1;break;}++count;}
 int rerr=errno;closedir(d);close(fd);if(oom||bad||rerr){if(overlay_fd>=0)close(overlay_fd);}
 if(oom){free(list);se_win_error(c,8);return c->error?c->error:se_crt_return(c,UINT64_MAX);}if(bad||rerr){free(list);return c->error=SE_TARGET;}
 if(overlay_fd>=0){ /* merge: overlay entries replace casefold-equal original names, others append; non-ASCII/long overlay names are skipped */
  DIR*od=fdopendir(overlay_fd);if(!od){close(overlay_fd);free(list);return c->error=SE_TARGET;}
  errno=0;while((de=readdir(od))){const char*nm=de->d_name;size_t L=strlen(nm);int skip=L>=260||!strcmp(nm,".")||!strcmp(nm,"..");
   for(size_t i=0;i<L&&!skip;++i)if((unsigned char)nm[i]<32||(unsigned char)nm[i]>126)skip=1;
   if(skip||!se_find64_name_match(pattern,nm))continue;
   size_t at=count;for(size_t i=0;i<count;++i)if(se_folder_ascii_equal(list[i].name,nm)){at=i;break;}
   if(at==count){if(count==capacity){if(capacity>SIZE_MAX/2/sizeof(*list)){oom=1;break;}size_t next=capacity*2;SeFindEntry64*grown=realloc(list,next*sizeof(*list));if(!grown){oom=1;break;}list=grown;capacity=next;}}
   SeFindEntry64 e;if(!se_find64_entry(dirfd(od),nm,&e))continue;list[at]=e;if(at==count)++count;errno=0;}
  closedir(od);if(oom){free(list);se_win_error(c,8);return c->error?c->error:se_crt_return(c,UINT64_MAX);}
 }
 if(!count){free(list);se_win_error(c,2);return c->error?c->error:se_crt_return(c,UINT64_MAX);}
 qsort(list,count,sizeof*list,se_find64_order);
 if(pthread_mutex_lock(&s->gate)){free(list);return c->error=SE_TRAP;}
 size_t slot=0;for(;slot<s->capacity;++slot)if(!s->searches[slot].token)break;
 if(slot==s->capacity){
  if(s->capacity>SIZE_MAX/2/sizeof(*s->searches)){pthread_mutex_unlock(&s->gate);free(list);se_win_error(c,8);return c->error?c->error:se_crt_return(c,UINT64_MAX);}
  size_t next=s->capacity?s->capacity*2:SE_FIND64_MAX;
  SeFindSearch64*grown=realloc(s->searches,next*sizeof(*grown));
  if(!grown){pthread_mutex_unlock(&s->gate);free(list);se_win_error(c,8);return c->error?c->error:se_crt_return(c,UINT64_MAX);}
  memset(grown+s->capacity,0,(next-s->capacity)*sizeof(*grown));s->searches=grown;s->capacity=next;
 }
 if(s->sequence>=UINT64_MAX-SE_FIND64_BASE-1){pthread_mutex_unlock(&s->gate);free(list);return se_capacity_stop64(c,"find_handle_tokens",s->sequence,UINT64_MAX-SE_FIND64_BASE-1,1),c->error;}
 if(se_find64_fill(c,out,&list[0])){pthread_mutex_unlock(&s->gate);free(list);return c->error;}
 uint64_t token=SE_FIND64_BASE+(++s->sequence);s->searches[slot]=(SeFindSearch64){token,list,count,1};pthread_mutex_unlock(&s->gate);
 return se_crt_return(c,token);
}
static inline int se_find_next_file_a_import(SeCpu*c,SeFind64*s){
 uint64_t token=se_winarg(c,0),out=se_winarg(c,1);if(c->error)return c->error;if(!s)return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;SeFindSearch64*f=NULL;for(size_t i=0;i<s->capacity;++i)if(s->searches[i].token&&s->searches[i].token==token)f=&s->searches[i];
 if(!f){pthread_mutex_unlock(&s->gate);se_win_error(c,6);return c->error?c->error:se_crt_return(c,0);}
 if(f->next>=f->count){pthread_mutex_unlock(&s->gate);se_win_error(c,18);return c->error?c->error:se_crt_return(c,0);}
 if(se_find64_fill(c,out,&f->entries[f->next])){pthread_mutex_unlock(&s->gate);return c->error;}
 ++f->next;pthread_mutex_unlock(&s->gate);return se_crt_return(c,1);
}
static inline int se_find_close_import(SeCpu*c,SeFind64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;if(!s)return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;for(size_t i=0;i<s->capacity;++i)if(s->searches[i].token&&s->searches[i].token==token){free(s->searches[i].entries);memset(&s->searches[i],0,sizeof s->searches[i]);pthread_mutex_unlock(&s->gate);return se_crt_return(c,1);}
 pthread_mutex_unlock(&s->gate);se_win_error(c,6);return c->error?c->error:se_crt_return(c,0);
}
#endif
