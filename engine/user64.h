/* Current runtime account profile, no Win32 token/impersonation/AD service.
 * Explicit ASCII profile for deterministic tests; real native account adapter
 * obtains the effective POSIX uid's name without exporting native pointers.
 */
#ifndef SE64_USER64_H
#define SE64_USER64_H
#include "win64.h"
#include "crt.h"
#include <pwd.h>
typedef struct{const char*name;}SeUser64;
static inline int se_native_user_name(char name[257]){
 struct passwd value,*result=NULL;char scratch[8192];if(getpwuid_r(geteuid(),&value,scratch,sizeof(scratch),&result)||!result||!result->pw_name)return 0;
 size_t n=strnlen(result->pw_name,257);if(!n||n>256)return 0;for(size_t i=0;i<n;++i)if((unsigned char)result->pw_name[i]>127)return 0;memcpy(name,result->pw_name,n+1);return 1;
}
static inline int se_get_user_name_a_import(SeCpu*c,const SeUser64*user){
 uint64_t buffer=se_winarg(c,0),size_address=se_winarg(c,1);if(c->error)return c->error;
 if(!user||!user->name)return c->error=SE_TARGET;
 size_t length=strnlen(user->name,257);if(!length||length>256)return c->error=SE_TARGET;for(size_t i=0;i<length;++i)if((unsigned char)user->name[i]>127)return c->error=SE_TARGET;
 if(!se_ptr(c,size_address,4,1))return c->error;uint32_t capacity=(uint32_t)se_load(c,size_address,4);if(c->error)return c->error;
 if(capacity<length+1){se_store(c,size_address,length+1,4);se_win_error(c,122);return c->error?c->error:se_crt_return(c,0);}
 if(!buffer)return c->error=SE_TARGET;uint8_t*out=se_ptr(c,buffer,length+1,1);if(!out)return c->error;memcpy(out,user->name,length+1);se_store(c,size_address,length+1,4);if(c->error)return c->error;return se_crt_return(c,1);
}
#endif
