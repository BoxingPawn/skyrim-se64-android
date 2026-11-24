/* Optional generated-body PAUSE handoff. The native architectural hint still
 * executes once. Old drivers lacking the weak export keep the hint-only path.
 * Scheduling policy and validation stay in the owning driver, never a body DSO.
 * No runtime.h/SeCpu ABI change; no skipped instruction or guest-state patch. */
#ifndef SE64_SPINWAIT64_H
#define SE64_SPINWAIT64_H
#include "runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
int se_execution_pause_dispatch64(SeCpu*) __attribute__((weak));
#ifdef __cplusplus
}
#endif
static inline int se_spinwait_pause64(SeCpu*c){
 if(c->error)return c->error;
 if(se_pause(c))return c->error;
 if(se_execution_pause_dispatch64){int rc=se_execution_pause_dispatch64(c);if(rc)return c->error=rc;}
 return c->error;
}
#endif
