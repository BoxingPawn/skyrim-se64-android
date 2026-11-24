/* Post-prefix SHGetFolderPathA over the SAME per-run known-folder roots the
 * prefix fixture and the rest of the folder machinery use (SeFolders64 from
 * folders64.h: CSIDL_PERSONAL -> <run>/Documents, CSIDL_LOCAL_APPDATA ->
 * <run>/LocalAppData). Differences from the prefix query profile: the caller
 * may combine CSIDL_FLAG_CREATE (0x8000) into the CSIDL - honoured only
 * because the per-run native root already exists, no directory is ever
 * created - and calls are no longer part of a bounded prefix recording.
 * Current-user queries with no access token and SHGFP_TYPE_CURRENT only;
 * SHGFP_TYPE_DEFAULT, other CSIDL flag bits and unknown CSIDLs stop.
 * round21:se64-glm-k32mod
 */
#ifndef SE64_FOLDERS_LOCAL64_H
#define SE64_FOLDERS_LOCAL64_H
#include "folders64.h"
#define SE_FOLDER_CSIDL_FLAG_CREATE64 UINT32_C(0x8000)
static inline int se_folder_path_local_a_import64(SeCpu*c,const SeFolders64*state){
 uint64_t window=se_winarg(c,0),folder=se_winarg(c,1),token=se_winarg(c,2),flags=se_winarg(c,3),dest=se_winarg(c,4);
 if(c->error)return c->error;
 if(window||token||(uint32_t)flags)return c->error=SE_TARGET; /* no HWND/token, SHGFP_TYPE_CURRENT only */
 if(!state||!state->folders||state->count>8)return c->error=SE_TARGET;
 uint32_t csidl=(uint32_t)folder;
 if(csidl&SE_FOLDER_CSIDL_FLAG_CREATE64)csidl&=~SE_FOLDER_CSIDL_FLAG_CREATE64; /* CREATE: root must exist below */
 const SeFolder64*mapping=NULL;
 for(size_t i=0;i<state->count;++i)if(state->folders[i].csidl==csidl){if(mapping)return c->error=SE_TARGET;mapping=state->folders+i;}
 if(!mapping||!mapping->guest_path||!mapping->native_directory)return c->error=SE_TARGET;
 size_t n=strnlen(mapping->guest_path,260);struct stat status;
 if(n<3||n>=260||mapping->guest_path[1]!=':'||mapping->guest_path[2]!='\\'||mapping->guest_path[n-1]=='\\')return c->error=SE_TARGET;
 if(stat(mapping->native_directory,&status)||!S_ISDIR(status.st_mode))return c->error=SE_TARGET;
 uint8_t*out=se_ptr(c,dest,260,1);if(!out)return c->error;
 memcpy(out,mapping->guest_path,n+1);
 return se_crt_return(c,0); /* S_OK, 32-bit HRESULT zero-extended */
}
#endif
