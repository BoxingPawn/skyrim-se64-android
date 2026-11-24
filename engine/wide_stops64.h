/* Declared stops for this batch: UTF-16 entry points that would need a
 * UTF-16->narrow bridge into file_streams64/file_handles64, and INI writing.
 * round21:se64-vb-saves2 CreateFileW is now a scoped save-profile route: the
 * UTF-16 path is narrowed ASCII-only, joined to the declared logical cwd like
 * the CreateFileA profile, the save-path policy gate applies inside the
 * declared Skyrim profile, and every path outside that profile keeps the
 * explicit stop (no general wide bridge is claimed).  WritePrivateProfileStringA
 * keeps its stop outside an implemented writable INI profile.
 * round21:se64-glm-k32res
 */
#ifndef SE64_WIDE_STOPS64_H
#define SE64_WIDE_STOPS64_H
#include "abi.h"
#include "file_handles64.h"
#include "save_scope64.h"
static inline int se_create_file_w_import(SeCpu*c,SeFile64*s){
 if(c->error)return c->error;
 uint64_t path=se_winarg(c,0),security=se_winarg(c,3),template_file=se_winarg(c,6);
 uint32_t access=(uint32_t)se_winarg(c,1),share=(uint32_t)se_winarg(c,2),disposition=(uint32_t)se_winarg(c,4),flags=(uint32_t)se_winarg(c,5);if(c->error)return c->error;
 if(!s||!path)return c->error=SE_TARGET;
 char name[260];size_t n;
 for(n=0;n<sizeof name;++n){if(path+2*n<path)return c->error=SE_MEMORY;unsigned unit=(unsigned)se_load(c,path+2*n,2);if(c->error)return c->error;if(!unit)break;if(unit>126)return c->error=SE_TARGET;name[n]=(char)unit;}
 if(!n||n==sizeof name)return c->error=SE_TARGET;name[n]=0;
 if(!(n>=3&&name[1]==':'&&(name[2]=='\\'||name[2]=='/'))){ /* relative names join the declared logical cwd, exactly like the CreateFileA profile */
  const char*cwd=s->guest_cwd;size_t k=cwd?strnlen(cwd,260):260;
  if(k<3||k>=260||cwd[1]!=':'||cwd[2]!='\\'||cwd[k-1]=='\\'||name[0]=='\\'||name[0]=='/'||strchr(name,':')||n+1>=260-k)return c->error=SE_TARGET;
  memmove(name+k+1,name,n+1);memcpy(name,cwd,k);name[k]='\\';
 }
 /* Declared CreateFileW backend: the Skyrim save profile only. */
 char scoped[SE_SAVE_SCOPE_PATH_MAX];size_t m=0;
 while(name[m]&&m<SE_SAVE_SCOPE_PATH_MAX){scoped[m]=name[m]=='/'?'\\':name[m];++m;}
 if(m==SE_SAVE_SCOPE_PATH_MAX)return c->error=SE_TARGET;
 scoped[m]=0;
 if(!se_save_path_profile64(scoped))return c->error=SE_TARGET;
 int writer=(access&0x40000000u)&&s->writable;
 if(se_save_scope_joined64(c,scoped,writer?SE_SAVE_PATH_WRITE:SE_SAVE_PATH_READ))return c->error;
 return se_file64_open_joined(c,s,name,security,template_file,access,share,disposition,flags);
}
static inline int se_write_private_profile_string_a_import(SeCpu*c){if(c->error)return c->error;return c->error=SE_TARGET;}
#endif
