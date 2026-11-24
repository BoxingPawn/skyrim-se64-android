/* round21:se64-glm-devices SHELL32 ShellExecuteA under the declared profile:
 * this port never launches, opens or creates anything. Every documented
 * request returns SE_ERR_NOASSOC (31) after the request is reported to an
 * explicitly passed host sink; the guest is not told any request succeeded and
 * LastError is left untouched (ShellExecute reports through its return value).
 * Argument strings are read read-only with a bounded length; a missing NUL
 * inside the bound is outside the profile and stops explicitly. */
#ifndef SE64_SHELL_EXECUTE64_H
#define SE64_SHELL_EXECUTE64_H
#include "crt.h"
enum{SE_SHELL_ERR_NOASSOC=31,SE_SHELL_STRING_MAX=260};
typedef void(*SeShellRequest64)(void*context,const char*verb,const char*file,const char*parameters,const char*directory,int show);
static inline int se_shell_string64(SeCpu*c,uint64_t address,char*into){
 if(!address){into[0]=0;return SE_OK;} /* NULL verb/parameters/directory are documented */
 for(unsigned i=0;i<=SE_SHELL_STRING_MAX;++i){
  if(i==SE_SHELL_STRING_MAX)return SE_TARGET; /* no NUL within the bound */
  uint8_t byte=(uint8_t)se_load(c,address+i,1);if(c->error)return c->error;
  into[i]=(char)byte;if(!byte)return SE_OK;
 }
 return SE_TARGET;
}
static inline int se_shell_execute_a_import(SeCpu*c,SeShellRequest64 report,void*context){
 uint64_t verb=se_winarg(c,1),file=se_winarg(c,2),parameters=se_winarg(c,3),directory=se_winarg(c,4);
 int32_t show=(int32_t)(uint32_t)se_winarg(c,5);if(c->error)return c->error;
 if(!report)return c->error=SE_TRAP; /* host sink is part of the engine, not the guest profile */
 if(!file)return c->error=SE_TARGET; /* NULL file is the documented invalid case, outside the profile */
 char v[SE_SHELL_STRING_MAX+1],f[SE_SHELL_STRING_MAX+1],p[SE_SHELL_STRING_MAX+1],d[SE_SHELL_STRING_MAX+1];
 int rc=se_shell_string64(c,verb,v);if(rc!=SE_OK)return c->error=rc;
 rc=se_shell_string64(c,file,f);if(rc!=SE_OK)return c->error=rc;
 rc=se_shell_string64(c,parameters,p);if(rc!=SE_OK)return c->error=rc;
 rc=se_shell_string64(c,directory,d);if(rc!=SE_OK)return c->error=rc;
 if(!se_ptr(c,c->r[4],8,0))return c->error; /* no report if the guest return is invalid */
 report(context,v,f,p,d,show); /* host-side record; nothing is executed */
 return se_crt_return(c,SE_SHELL_ERR_NOASSOC);
}
#endif
