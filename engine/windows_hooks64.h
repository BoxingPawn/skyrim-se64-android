/* Low-level keyboard/mouse hook registrations: tokens only. The hook is never
 * invoked because this runtime has no native event injection into the guest,
 * so a registered WH_KEYBOARD_LL/WH_MOUSE_LL hook silently observes nothing
 * (documented gap, not a Windows conformance claim). Other hook ids stop.
 * CallNextHookEx with no chain returns 0, the documented no-next-hook value. */
#ifndef SE64_WINDOWS_HOOKS64_H
#define SE64_WINDOWS_HOOKS64_H
#include "win64.h"
enum{SE_HOOKS_MAX64=8,SE_HOOK_KEYBOARD_LL64=13,SE_HOOK_MOUSE_LL64=14};
#define SE_HOOK_TOKEN_BASE64 UINT64_C(0x7d00000000)
typedef struct{uint64_t tokens[SE_HOOKS_MAX64];unsigned count;uint64_t sequence;}SeWindowsHooks64;
static inline int se_set_windows_hook_ex_a_import(SeCpu*c,SeWindowsHooks64*hooks){
 uint32_t id=(uint32_t)se_winarg(c,0);uint64_t procedure=se_winarg(c,1),module=se_winarg(c,2);
 uint32_t thread=(uint32_t)se_winarg(c,3);if(c->error)return c->error;
 if(!hooks||hooks->count>SE_HOOKS_MAX64||(id!=SE_HOOK_KEYBOARD_LL64&&id!=SE_HOOK_MOUSE_LL64))return c->error=SE_TARGET;
 if(!procedure||thread||hooks->count==SE_HOOKS_MAX64||hooks->sequence==UINT32_MAX)return c->error=SE_TARGET;
 (void)module; /* low-level global hooks: module handle does not affect this model */
 uint64_t token=SE_HOOK_TOKEN_BASE64+(++hooks->sequence);hooks->tokens[hooks->count++]=token;
 return se_crt_return(c,token);
}
static inline int se_unhook_windows_hook_ex_import(SeCpu*c,SeWindowsHooks64*hooks){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!hooks||hooks->count>SE_HOOKS_MAX64)return c->error=SE_TARGET;
 for(unsigned i=0;i<hooks->count;++i)if(hooks->tokens[i]==token){
  hooks->tokens[i]=hooks->tokens[--hooks->count];return se_crt_return(c,1);
 }
 se_win_error(c,1424);return c->error?c->error:se_crt_return(c,0); /* ERROR_INVALID_HOOK_HANDLE */
}
static inline int se_call_next_hook_ex_import(SeCpu*c,const SeWindowsHooks64*hooks){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!hooks||hooks->count>SE_HOOKS_MAX64)return c->error=SE_TARGET;
 if(token){int live=0;for(unsigned i=0;i<hooks->count;++i)if(hooks->tokens[i]==token)live=1;
  if(!live)return c->error=SE_TARGET;}
 (void)se_winarg(c,1);(void)se_winarg(c,2);(void)se_winarg(c,3);if(c->error)return c->error;
 return se_crt_return(c,0); /* no chain below this token */
}
#endif
