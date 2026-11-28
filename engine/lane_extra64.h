/* Opt-in lane (epoch READER) variants of the hottest nearly-pure provider
 * imports, served when SE64_LANE_IMPORTS=1 under all-v2 (see execution.h):
 *   SRW lock acquire/release (exclusive+shared) and memcpy/memmove/memset.
 * The SRW word protocol is the unchanged srwlock64.h model (0 free, 1 exclusive,
 * 2n shared); R21 par6 moved it into an internally-locked registry keyed by guest
 * address, so concurrent lanes need no exclusive turn. The lane's uncontended
 * transitions take the lock's node gate (trylock - never block), and releases
 * broadcast the node condvar so import-side waiters cannot lose a wakeup.
 * Anything that would block, a busy gate, or any state the model does not
 * produce, returns SE_CS_LANE_FALLBACK with NO state changed and the unchanged
 * exclusive implementation then decides (block/stop/trap). */
#ifndef SE64_LANE_EXTRA64_H
#define SE64_LANE_EXTRA64_H
#include "execution.h"
#include "srwlock64.h"
#include "crt.h"
#include "string_concat.h"
#include "toupper64.h"
#include "ctype64.h"
#include "memory_compare.h"
#include "string_search64.h"
#include "strncmp64.h"
#include "atoi64.h"
#include "dynamic_tls.h"
#include "string_compare64.h"
#include "sleep64.h"
#include "lane_stats64.h"
#define SE_LANE_THUNK_SRW_REL_EXCL UINT64_C(0x70010006d0)
#define SE_LANE_THUNK_SRW_REL_SHARED UINT64_C(0x70010006e0)
#define SE_LANE_THUNK_SRW_ACQ_EXCL UINT64_C(0x70010006f0)
#define SE_LANE_THUNK_SRW_ACQ_SHARED UINT64_C(0x7001000700)
#define SE_LANE_THUNK_MEMMOVE UINT64_C(0x7001001720)
#define SE_LANE_THUNK_MEMCPY UINT64_C(0x7001001730)
#define SE_LANE_THUNK_MEMSET UINT64_C(0x70010017c0)
#define SE_LANE_THUNK_STRCAT_S UINT64_C(0x7001001a20)
#define SE_LANE_THUNK_STRCPY_S UINT64_C(0x7001001b60)
#define SE_LANE_THUNK_STRNCPY_S UINT64_C(0x7001001b00)
#define SE_LANE_THUNK_STRICMP UINT64_C(0x7001001b10)
#define SE_LANE_THUNK_STRNICMP UINT64_C(0x7001001b40)
#define SE_LANE_THUNK_TOLOWER UINT64_C(0x7001001ac0)
#define SE_LANE_THUNK_TOUPPER UINT64_C(0x7001001a70)
#define SE_LANE_THUNK_ISSPACE UINT64_C(0x70010019a0)
#define SE_LANE_THUNK_ISXDIGIT UINT64_C(0x70010019c0)
#define SE_LANE_THUNK_ISUPPER UINT64_C(0x7001001a00)
#define SE_LANE_THUNK_ISALNUM UINT64_C(0x7001001a90)
#define SE_LANE_THUNK_ISDIGIT UINT64_C(0x7001001aa0)
#define SE_LANE_THUNK_ISALPHA UINT64_C(0x7001001b50)
#define SE_LANE_THUNK_MEMCMP UINT64_C(0x7001001710)
#define SE_LANE_THUNK_STRCHR UINT64_C(0x70010017a0)
#define SE_LANE_THUNK_STRCMP UINT64_C(0x7001001ad0)
#define SE_LANE_THUNK_STRNCMP UINT64_C(0x7001001b20)
#define SE_LANE_THUNK_ATOI UINT64_C(0x7001002090)
#define SE_LANE_THUNK_ATOL UINT64_C(0x70010020e0)
#define SE_LANE_THUNK_SWITCH UINT64_C(0x7001000480)
#define SE_LANE_THUNK_SLEEP UINT64_C(0x7001000880)
#define SE_LANE_THUNK_SLEEPEX UINT64_C(0x7001000530)
/* Pure CRT string lanes. Each runs the UNCHANGED handler (strcat_s,
 * strcpy_s/strncpy_s via se_crt_copy_s, _stricmp/_strnicmp/tolower via
 * se_crt_import) as an epoch reader: they touch only guest bytes through the
 * pinned region snapshot and the calling CPU. A lane may never reach an error,
 * constraint or invalid-parameter path (those write errno / call guest
 * handlers / stop), so the copy functions are first PRE-VALIDATED with a
 * read-only scan that mirrors the handler's conditions; the read-only
 * handlers (strcat_s validates before it writes, the comparisons never write)
 * are run and, if they report any error, the step counter and error are
 * restored and the exclusive path reproduces the outcome. */
static inline int se_lane_string_undo64(SeCpu*c,uint64_t steps){c->steps=steps;c->error=0;return SE_CS_LANE_FALLBACK;}
/* 1 = handler would succeed (no constraint/stop), 0 = use exclusive path. Reads
 * only; never writes guest memory or c. strncpy_s: complete=0 uses r[4] count. */
static inline int se_lane_copy_precheck64(SeCpu*c,int complete){
 uint64_t dest=se_winarg(c,0),cap=se_winarg(c,1),src=se_winarg(c,2),count=complete?UINT64_MAX:se_winarg(c,3);
 if(c->error||!dest||!cap||!src)return 0;
 if(!complete&&count==UINT64_MAX)return 0; /* _TRUNCATE: exclusive path */
 if(!se_crt_ptr_fast64(c,dest,(size_t)cap,1)){c->error=0;return 0;}
 if(c->error){c->error=0;return 0;}
 for(uint64_t used=0;;++used){
  if(!complete&&used==count)return 1; /* wrote `used` bytes then NUL */
  uint64_t a=src+used;if(a<src)return 0;
  if(a>=dest&&a-dest<cap)return 0;
  if(used>=c->step_limit-c->steps)return 0; /* step budget: exclusive path owns the stop */
  unsigned b=(unsigned)se_load(c,a,1);if(c->error){c->error=0;return 0;}
  if(!b)return 1;
  if(used==cap-1)return 0; /* overflow => constraint handler */
 }
}
static inline int se_lane_string64(SeCpu*c,SeExecutionTurn*t,SeCrt*crt,uint64_t target){
 if(!se_execution_lane_pure_ok64(c,t)||!se_crt_ptr_fast64(c,c->r[4],8,0)){c->error=0;return SE_CS_LANE_FALLBACK;}
 uint64_t steps=c->steps;int rc;
 switch(target){
 case SE_LANE_THUNK_STRCPY_S:if(!se_lane_copy_precheck64(c,1))return SE_CS_LANE_FALLBACK;rc=se_crt_import(c,crt,SE_CRT_STRCPY_S);break;
 case SE_LANE_THUNK_STRNCPY_S:if(!se_lane_copy_precheck64(c,0))return SE_CS_LANE_FALLBACK;rc=se_crt_import(c,crt,SE_CRT_STRNCPY_S);break;
 case SE_LANE_THUNK_STRCAT_S:rc=se_strcat_s_import(c);break;
 case SE_LANE_THUNK_STRICMP:rc=se_crt_import(c,crt,SE_CRT_STRICMP);break;
 case SE_LANE_THUNK_STRNICMP:rc=se_crt_import(c,crt,SE_CRT_STRNICMP);break;
 case SE_LANE_THUNK_TOLOWER:rc=se_crt_import(c,crt,SE_CRT_TOLOWER);break;
 default:return SE_CS_LANE_FALLBACK;}
 if(rc||c->error)return se_lane_string_undo64(c,steps);
 return rc;
}
/* Pure read-only core functions (the header implementations behind the
 * driver wrappers; the wrappers add only diagnostic logging/recording, which a
 * lane skips): toupper/ctype/memcmp/strchr/strcmp/strncmp/atoi/atol. They read
 * guest bytes and the calling CPU and write only RAX/RIP/RSP after every read
 * succeeded, so an error leaves nothing to undo except steps/error. */
static inline int se_lane_pure_core64(SeCpu*c,SeExecutionTurn*t,uint64_t target){
 if(!se_execution_lane_pure_ok64(c,t))return SE_CS_LANE_FALLBACK;
 uint64_t steps=c->steps;int rc;
 switch(target){
 case SE_LANE_THUNK_TOUPPER:rc=se_toupper_import64(c);break;
 case SE_LANE_THUNK_ISSPACE:rc=se_ctype_import64(c,SE_CTYPE_SPACE);break;
 case SE_LANE_THUNK_ISXDIGIT:rc=se_ctype_import64(c,SE_CTYPE_XDIGIT);break;
 case SE_LANE_THUNK_ISUPPER:rc=se_ctype_import64(c,SE_CTYPE_UPPER);break;
 case SE_LANE_THUNK_ISALNUM:rc=se_ctype_import64(c,SE_CTYPE_ALNUM);break;
 case SE_LANE_THUNK_ISDIGIT:rc=se_ctype_import64(c,SE_CTYPE_DIGIT);break;
 case SE_LANE_THUNK_ISALPHA:rc=se_ctype_import64(c,SE_CTYPE_ALPHA);break;
 case SE_LANE_THUNK_MEMCMP:rc=se_memcmp_import(c);break;
 case SE_LANE_THUNK_STRCHR:rc=se_strchr_import(c);break;
 case SE_LANE_THUNK_STRCMP:rc=se_strcmp_import(c);break;
 case SE_LANE_THUNK_STRNCMP:rc=se_strncmp_import64(c);break;
 case SE_LANE_THUNK_ATOI:case SE_LANE_THUNK_ATOL:rc=se_atoi_import64(c);break;
 default:return SE_CS_LANE_FALLBACK;}
 if(rc||c->error)return se_lane_string_undo64(c,steps);
 return rc;
}
/* TlsGetValue / TlsSetValue (dynamic_tls.h): the unchanged handler under its own
 * registry gate plus the calling thread's native TLS row (pthread key), so it
 * needs neither the exclusive epoch nor any other lane's state. TlsAlloc/TlsFree
 * stay exclusive (they change which slots are active). An error stop restores
 * steps/error and falls back. */
static inline int se_lane_dtls64(SeCpu*c,SeExecutionTurn*t,SeDynamicTls*d,unsigned api){
 if(!d||(api!=SE_DTLS_GET&&api!=SE_DTLS_SET)||!se_execution_lane_pure_ok64(c,t)||!se_crt_ptr_fast64(c,c->r[4],8,0)){if(c)c->error=0;return SE_CS_LANE_FALLBACK;}
 uint64_t steps=c->steps;
 int rc=se_dtls_import(c,d,api);
 if(rc||c->error)return se_lane_string_undo64(c,steps);
 return rc;
}
/* SwitchToThread as an epoch-reader lane. Windows: nonzero iff the call made
 * the processor switch to another ready thread, 0 if none was ready. OBSERVABLE
 * CHOICE (documented in docs/SE64-LANE-SYNC.md): the result is 1 iff, at the
 * call, at least one OTHER guest lane was a runnable epoch reader (not paused
 * in a wait/sleep import and not the exclusive provider), else 0. Both values
 * are Windows-valid; no guest register other than RAX (and the pops of the
 * genuine return) changes, no turn handoff happens (lanes run truly in parallel,
 * the native yield is sched_yield with the epoch released so exclusive sections
 * are never delayed by the spinner). */
static inline int se_lane_switch_to_thread64(SeCpu*c,SeExecutionTurn*t){
 if(!se_execution_lane_pure_ok64(c,t)||!t->process||!t->process->epoch_enabled)return SE_CS_LANE_FALLBACK;
 if(!se_crt_ptr_fast64(c,c->r[4],8,0)){c->error=0;return SE_CS_LANE_FALLBACK;}
 unsigned readers=__atomic_load_n(&t->process->epoch_readers,__ATOMIC_ACQUIRE);
 unsigned others=readers>1?1:0;
 se_execution_epoch_pause64(t);
 sched_yield();
 se_execution_epoch_resume64(t);
 return se_crt_return(c,others);
}
/* Sleep(ms) / SleepEx(ms,FALSE) as lanes. Zero and finite sleeps reuse the
 * unchanged se_execution_sleep_wait64 lane branches; INFINITE, alertable
 * SleepEx and any non-lane state keep the exclusive implementation. */
static inline int se_lane_sleep64(SeCpu*c,SeExecutionTurn*t,const SeTimeScale64*scale,int ex){
 if(!se_execution_lane_pure_ok64(c,t)||!se_execution_parallel_all64(t))return SE_CS_LANE_FALLBACK;
 uint32_t ms=(uint32_t)c->r[1];
 if(ms==UINT32_MAX)return SE_CS_LANE_FALLBACK;
 if(ex&&(uint32_t)c->r[2])return SE_CS_LANE_FALLBACK;
 if(!se_crt_ptr_fast64(c,c->r[4],8,0)){c->error=0;return SE_CS_LANE_FALLBACK;}
 uint64_t result=c->r[0];
 if(se_execution_sleep_wait64(c,t,scale))return c->error;
 return se_crt_return(c,ex?0:result); /* Sleep is VOID, SleepEx returns 0 */
}
static inline int se_lane_srw64(SeCpu*c,SeExecutionTurn*t,unsigned op){
 if(!se_execution_lane_pure_ok64(c,t))return SE_CS_LANE_FALLBACK;
 uint64_t address=c->r[1];
 if(!address||(address&7))return SE_CS_LANE_FALLBACK;
 if(!se_crt_ptr_fast64(c,c->r[4],8,0)){c->error=0;return SE_CS_LANE_FALLBACK;}
 if(!se_crt_ptr_fast64(c,address,8,1)){c->error=0;return SE_CS_LANE_FALLBACK;}
 /* R21 par6 + R21 srwfast1: the lane's uncontended transitions use the SAME registry
  * nodes and the SAME node gate as the import route, now through the registry-free fast
  * path (per-thread node cache, ONE gate trylock, the par6 decision body). The release
  * broadcast is waiter-conditional under the gate, so a lane release can never lose a
  * wakeup against an import-side waiter. A busy gate, any non-admit state or a stop
  * shape declines with the CPU unchanged: the exclusive implementation decides. */
 SeSrwNode64*node=se_srw_node64(address);
 if(!node){c->error=0;return SE_CS_LANE_FALLBACK;}
 int rc=se_srw_lane_op64(c,node,address,op);
 if(rc)return SE_CS_LANE_FALLBACK;
 if(c->error){c->error=0;return SE_CS_LANE_FALLBACK;}
 return 0;
}
static inline int se_lane_extra_dispatch64(SeCpu*c,SeExecutionTurn*t,uint64_t target,SeCrt*crt,const SeTimeScale64*scale){
 switch(target){
 case SE_LANE_THUNK_STRCAT_S:case SE_LANE_THUNK_STRCPY_S:case SE_LANE_THUNK_STRNCPY_S:case SE_LANE_THUNK_STRICMP:case SE_LANE_THUNK_STRNICMP:case SE_LANE_THUNK_TOLOWER:return se_lane_string64(c,t,crt,target);
 case SE_LANE_THUNK_TOUPPER:case SE_LANE_THUNK_ISSPACE:case SE_LANE_THUNK_ISXDIGIT:case SE_LANE_THUNK_ISUPPER:case SE_LANE_THUNK_ISALNUM:case SE_LANE_THUNK_ISDIGIT:case SE_LANE_THUNK_ISALPHA:case SE_LANE_THUNK_MEMCMP:case SE_LANE_THUNK_STRCHR:case SE_LANE_THUNK_STRCMP:case SE_LANE_THUNK_STRNCMP:case SE_LANE_THUNK_ATOI:case SE_LANE_THUNK_ATOL:return se_lane_pure_core64(c,t,target);
 case SE_LANE_THUNK_SWITCH:return se_lane_switch_to_thread64(c,t);
 case SE_LANE_THUNK_SLEEP:return se_lane_sleep64(c,t,scale,0);
 case SE_LANE_THUNK_SLEEPEX:return se_lane_sleep64(c,t,scale,1);
 case SE_LANE_THUNK_SRW_REL_EXCL:return se_lane_srw64(c,t,SE_SRW_RELEASE_EXCLUSIVE64);
 case SE_LANE_THUNK_SRW_REL_SHARED:return se_lane_srw64(c,t,SE_SRW_RELEASE_SHARED64);
 case SE_LANE_THUNK_SRW_ACQ_EXCL:return se_lane_srw64(c,t,SE_SRW_ACQUIRE_EXCLUSIVE64);
 case SE_LANE_THUNK_SRW_ACQ_SHARED:return se_lane_srw64(c,t,SE_SRW_ACQUIRE_SHARED64);
 case SE_LANE_THUNK_MEMMOVE:case SE_LANE_THUNK_MEMCPY:case SE_LANE_THUNK_MEMSET:
  if(!se_execution_lane_pure_ok64(c,t)||!se_crt_ptr_fast64(c,c->r[4],8,0)){c->error=0;return SE_CS_LANE_FALLBACK;}
  return se_crt_import(c,crt,target==SE_LANE_THUNK_MEMMOVE?SE_CRT_MEMMOVE:target==SE_LANE_THUNK_MEMCPY?SE_CRT_MEMCPY:SE_CRT_MEMSET);
 default:return SE_CS_LANE_FALLBACK;}
}
#endif
