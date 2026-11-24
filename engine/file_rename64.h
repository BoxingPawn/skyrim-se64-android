/* round21:se64-glm-saves UCRT rename(old,new) over the se64-glm-files3
 * mutation mapping: the original's save commit path writes
 * Documents\My Games\Skyrim Special Edition\Saves\<name>.ess.tmp, rotates the
 * ".bak" chain with _access/DeleteFileA (BGSSaveLoadManager 0x140611d60:
 * dest ".bak" removed first because Windows rename never replaces) and then
 * commits with rename(temp,final) (0x140611ef1; the ".tes" writer 0x1401c53b0
 * uses the same UCRT rename). Declared UCRT/MsvcCRT semantics: MoveFileExW
 * without REPLACE_EXISTING under the hood, so an existing destination fails
 * ERROR_ALREADY_EXISTS -> errno EEXIST; a directory destination fails
 * ERROR_ACCESS_DENIED -> EACCES; missing source ERROR_FILE_NOT_FOUND /
 * ERROR_PATH_NOT_FOUND -> ENOENT; read-only mapped roots ERROR_ACCESS_DENIED
 * -> EACCES. Failures return -1, set errno in the caller-selected CRT cell and
 * LastError of the failed OS operation; success (0) touches neither. Paths,
 * casefold mapping and the live-SeFile64-share stop are exactly the
 * MoveFileA profile of file_mutate64.h. rename(old,old) (identical joined
 * paths) and cross-mapping renames that would need Win32 copy semantics are
 * explicit stops. errno values use the host macros (2/13/17 match UCRT).
 * round21:se64-glm-revfix the destination check is no longer a separate
 * check-then-rename: the move itself is a no-replace rename (renameat2
 * RENAME_NOREPLACE, link+unlink fallback), so a destination created after the
 * pre-check fails EEXIST/183 instead of being silently overwritten (a racing
 * directory creator also answers 183, not the dir-specific ACCESS_DENIED), and
 * a directory with a live open child below it is an explicit stop like the
 * plain live-handle case. */
#ifndef SE64_FILE_RENAME64_H
#define SE64_FILE_RENAME64_H
#include "file_mutate64.h"
#include "save_scope64.h"
static inline int se_rename_errno(uint32_t win,uint32_t*errno_value){
 /* UCRT __acrt_errno_map_os_error profile for MoveFileExW failures. */
 switch(win){case 2:case 3:*errno_value=ENOENT;return 1;case 5:*errno_value=EACCES;return 1;case 183:*errno_value=EEXIST;return 1;default:return 0;}
}
static inline int se_rename_fail(SeCpu*c,const SeCrt*errno_crt,uint32_t win){
 uint32_t value;if(!se_rename_errno(win,&value))return c->error=SE_TARGET;
 se_store(c,errno_crt->base+CRT_ERRNO,value,4);if(c->error)return c->error;
 se_win_error(c,win);return c->error?c->error:se_crt_return(c,UINT32_MAX);
}
static inline int se_rename_import64(SeCpu*c,const SeFileMutate64*state,const SeCrt*errno_crt){
 uint64_t existing=se_winarg(c,0),target=se_winarg(c,1);if(c->error)return c->error;
 if(!state||!state->folders||!errno_crt||!existing||!target)return c->error=SE_TARGET;
 char old_name[260],new_name[260];
 if(!se_mutate_read_path(c,state->guest_cwd,existing,old_name))return c->error;
 if(!se_mutate_read_path(c,state->guest_cwd,target,new_name))return c->error;
 if(se_save_scope_route64(c,old_name,SE_SAVE_PATH_MUTATE))return c->error;
 if(se_save_scope_route64(c,new_name,SE_SAVE_PATH_MUTATE))return c->error;
 if(se_mutate_preflight64(c))return c->error;
 if(!se_ptr(c,errno_crt->base+CRT_ERRNO,4,1))return c->error;
 if(!strcmp(old_name,new_name))return c->error=SE_TARGET; /* rename(a,a): Windows/POSIX disagree; outside profile */
 char old_leaf[260],new_leaf[260];uint32_t error;const SeFolder64*old_map,*new_map;
 int old_parent=se_folder_parent_path_map(c,state->folders,old_name,old_leaf,&error,&old_map);if(c->error)return c->error;
 if(old_parent<0)return se_rename_fail(c,errno_crt,error);
 struct stat source;
 if(fstatat(old_parent,old_leaf,&source,AT_SYMLINK_NOFOLLOW)){int native=errno;close(old_parent);
  error=native==ENOENT?2:se_directory_error(native);
  if(!error)return c->error=SE_TARGET;
  return se_rename_fail(c,errno_crt,error);}
 if(!S_ISREG(source.st_mode)&&!S_ISDIR(source.st_mode)){close(old_parent);return c->error=SE_TARGET;}
 if(!old_map->writable){close(old_parent);return se_rename_fail(c,errno_crt,5);} /* read-only source root */
 int new_parent=se_folder_parent_path_map(c,state->folders,new_name,new_leaf,&error,&new_map);
 if(c->error){close(old_parent);return c->error;}
 if(new_parent<0){close(old_parent);return se_rename_fail(c,errno_crt,error);}
 if(!new_map->writable){close(old_parent);close(new_parent);return se_rename_fail(c,errno_crt,5);} /* read-only destination root */
 struct stat destination;
 if(!fstatat(new_parent,new_leaf,&destination,AT_SYMLINK_NOFOLLOW)){int native=errno;close(old_parent);close(new_parent);
  if(!S_ISDIR(destination.st_mode)&&!S_ISREG(destination.st_mode))return c->error=SE_TARGET;
  uint32_t win=S_ISDIR(destination.st_mode)?5:183; /* MoveFileEx: existing dir -> ACCESS_DENIED, file -> ALREADY_EXISTS */
  return se_rename_fail(c,errno_crt,win);}
 else if(errno!=ENOENT){int native=errno;close(old_parent);close(new_parent);
  error=se_directory_error(native);if(!error)return c->error=SE_TARGET;
  return se_rename_fail(c,errno_crt,error);}
 int in_use=state->handles?se_mutate_file_open(state->handles,old_parent,old_leaf):0;
 if(in_use<0){close(old_parent);close(new_parent);return c->error=SE_TRAP;}
 if(in_use){close(old_parent);close(new_parent);return c->error=SE_TARGET;} /* live Win32 share mode */
 if(S_ISDIR(source.st_mode)&&state->handles){ /* open children keep the directory in place */
  int below=se_rename_open_below(state->handles,old_parent,old_leaf);
  if(below){close(old_parent);close(new_parent);return c->error=SE_TARGET;} /* share mode below / no /proc answer */
 }
 int moved=se_rename_noreplace(old_parent,old_leaf,new_parent,new_leaf,S_ISDIR(source.st_mode)!=0);int native=errno;
 close(old_parent);close(new_parent);
 if(!moved)return se_crt_return(c,0); /* success: errno and LastError untouched, like UCRT */
 if(moved==1)return se_rename_fail(c,errno_crt,183); /* destination appeared after the check: never replaced */
 if(native==EXDEV)return c->error=SE_TARGET; /* Windows copies across volumes; not modelled */
 if(native==ENOSYS)return c->error=SE_TARGET; /* kernel without atomic no-replace for directories */
 error=se_directory_error(native);if(!error)return c->error=SE_TARGET;
 return se_rename_fail(c,errno_crt,error);
}
#endif
