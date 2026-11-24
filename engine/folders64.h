/* Explicit known-folder mappings for an owned native startup sandbox.
 * Query only: no mkdir, Windows registry, impersonation, redirection or file
 * opening. Current-user/current-path requests with no CSIDL flags only.
 * Missing native directories and unsupported profiles stop explicitly rather
 * than inventing successful Windows paths or HRESULT failure semantics.
 */
#ifndef SE64_FOLDERS64_H
#define SE64_FOLDERS64_H
#include "crt.h"
#include <sys/stat.h>
/* Optional trailing field (default 0 by C partial initialization): 0 keeps the
 * read-only query profile of every existing fixture (GOG install Data); 1 lets
 * the round21:se64-glm-files3 mutation family (DeleteFileA/MoveFileA/
 * SetFileAttributesA) modify native entries under this mapping only. */
typedef struct{uint32_t csidl;const char *guest_path,*native_directory;unsigned writable;}SeFolder64;
enum{SE_FOLDER_ASCII_CASEFOLD=1,SE_FOLDER_LONGEST_PREFIX=2};
/* Default zero preserves existing exact-case startup fixtures. Opt in only
 * for declared Windows-style ASCII file roots; not Unicode case folding. */
typedef struct{const SeFolder64 *folders;size_t count;unsigned flags;}SeFolders64;
static inline int se_folder_path_a_import(SeCpu*c,const SeFolders64*state){
 uint64_t window=se_winarg(c,0),folder=se_winarg(c,1),token=se_winarg(c,2),flags=se_winarg(c,3),dest=se_winarg(c,4);
 if(c->error)return c->error;
 if(window||token||(uint32_t)flags||!state||!state->folders||state->count>8)return c->error=SE_TARGET;
 const SeFolder64 *mapping=NULL;
 for(size_t i=0;i<state->count;++i)if(state->folders[i].csidl==(uint32_t)folder){if(mapping)return c->error=SE_TARGET;mapping=state->folders+i;}
 if(!mapping||!mapping->guest_path||!mapping->native_directory)return c->error=SE_TARGET;
 size_t n=strnlen(mapping->guest_path,260);struct stat status;
 if(n<3||n>=260||mapping->guest_path[1]!=':'||mapping->guest_path[2]!='\\'||mapping->guest_path[n-1]=='\\'||stat(mapping->native_directory,&status)||!S_ISDIR(status.st_mode))return c->error=SE_TARGET;
 uint8_t *out=se_ptr(c,dest,260,1);if(!out)return c->error;
 memcpy(out,mapping->guest_path,n+1);
 return se_crt_return(c,0); /* S_OK, 32-bit HRESULT zero-extended. */
}
#endif
