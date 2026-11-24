/* The Sleep family is valid before and after the strict-prefix checkpoint.
 * Both main/child turns use their actual execution_context; no fallback turn
 * or guest register/return-slot repair. Native/scaled clocks advance naturally
 * during the released turn. No logical-clock jumps are injected by Sleep(0).
 */
#ifndef SE64_SLEEP_GATE64_H
#define SE64_SLEEP_GATE64_H
#include "thread_misc64.h"
enum{SE_SLEEP64_SLEEP,SE_SLEEP64_SLEEP_EX,SE_SLEEP64_SWITCH};
static inline int se_sleep_gate_import64(SeCpu*c,unsigned api,const SeTimeScale64*scale,SeSleepApcPending64 pending,void*context){
 SeExecutionTurn*turn=c->execution_context;
 switch(api){
 case SE_SLEEP64_SLEEP:return se_execution_sleep_import_scaled(c,turn,scale);
 case SE_SLEEP64_SLEEP_EX:return se_sleep_ex_profile64(c,turn,scale,pending,context);
 case SE_SLEEP64_SWITCH:return se_switch_to_thread_import64(c,turn);
 default:return c->error=SE_TARGET;
 }
}
#endif
