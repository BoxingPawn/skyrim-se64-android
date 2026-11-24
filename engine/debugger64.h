/* IsDebuggerPresent: declared profile "no user-mode debugger attached" -> FALSE.
 * Only RAX and the return pop change; LastError is untouched (the API does not set it). */
#ifndef SE64_DEBUGGER64_H
#define SE64_DEBUGGER64_H
#include "crt.h"
static inline int se_is_debugger_present_import64(SeCpu*c){
 if(c->error)return c->error;uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error; /* preflight: unchanged on a bad stack */
 c->r[0]=0;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
