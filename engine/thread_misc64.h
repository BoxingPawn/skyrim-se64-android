/* KERNEL32/UCRT thread-misc imports over the existing bounded registries:
 * GetExitCodeThread, SwitchToThread, SleepEx, SetThreadAffinityMask,
 * SetThreadIdealProcessor (declared 8-CPU profile), SuspendThread and
 * TerminateThread (explicit stops), UCRT _beginthreadex/_endthreadex/_endthread.
 * State structs are passed explicitly; per-thread policy lives in a bounded
 * side table keyed by registry slot AND thread identity (default affinity 0xFF, default
 * ideal processor 0 -- PROFILE assumption, docs only define the return as the
 * previous ideal processor). The AMD64 query sentinel is 64, not 255. No real CPU migration is performed: the guest is
 * single-process cooperative, this is bookkeeping plus honest stops only. */
#ifndef SE64_THREAD_MISC64_H
#define SE64_THREAD_MISC64_H
#include "guest_threads.h"
#include "sleep64.h"
enum{SE_THREAD_POLICY_CPUS=8,SE_MAXIMUM_PROCESSORS=64};
/* The extra record is for the certified main thread outside the child registry.
 * Identity, rather than slot alone, prevents stale state after handle reuse. */
typedef struct{pthread_mutex_t gate;uint64_t affinity[SE_THREAD_MAX+1];uint32_t ideal[SE_THREAD_MAX+1];uint32_t identity[SE_THREAD_MAX+1];}SeThreadPolicy;
static inline int se_thread_policy_setup(SeThreadPolicy*p){
 memset(p,0,sizeof(*p));
 for(unsigned i=0;i<=SE_THREAD_MAX;++i){p->affinity[i]=(UINT64_C(1)<<SE_THREAD_POLICY_CPUS)-1;p->ideal[i]=0;}
 return pthread_mutex_init(&p->gate,NULL);
}
static inline int se_thread_policy_destroy(SeThreadPolicy*p){return pthread_mutex_destroy(&p->gate);}
static inline unsigned se_thread_slot64(uint64_t h){
 if(!se_thread_range(h)||(h-SE_THREAD_BASE)%16)return SE_THREAD_MAX;
 /* Handles carry a generation: the policy table stays keyed by slot. Callers
  * validate the handle (and thus the generation) against the registry. */
 return (unsigned)(((h-SE_THREAD_BASE)/16)%SE_THREAD_MAX);
}
/* GetExitCodeThread(handle, lpExitCode): STILL_ACTIVE(259) until finished. */
static inline int se_get_exit_code_thread_import64(SeCpu*c,SeThreads*t){
 uint64_t h=se_winarg(c,0);if(c->error)return c->error;
 if(h==SE_CURRENT_THREAD_PSEUDO)return c->error=SE_TARGET; /* pseudo handle: not resolved here */
 return se_thread_import(c,t,SE_THREAD_EXITCODE);
}
/* SwitchToThread: in the serialized guest-processor profile, TRUE only if
 * another guest turn actually ran. Our own reacquire contributes one to the
 * generation delta. A native sched_yield alone does not establish success.
 * This is not Windows affinity/processor scheduling conformance.
 * Opt-in (SE64_STT_BACKOFF=1): a run of >=16 consecutive no-success calls
 * (sleep64.h state machine) naps 20 us..1 ms with the turn released instead of
 * taking a fresh FIFO admission ticket; the generation delta still spans the
 * whole operation, and a success resets the run. */
static inline int se_switch_to_thread_import64(SeCpu*c,SeExecutionTurn*turn){
 if(!turn||!turn->held||!turn->process)return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint64_t generation=__atomic_load_n(&turn->process->generation,__ATOMIC_SEQ_CST);
 unsigned nap=se_stt_nap_begin64();
 if(nap){ /* one SwitchToThread call, one turn handoff; the nap replaces only the immediate FIFO re-admission churn */
  if(se_execution_leave(turn))return c->error=SE_TARGET;
  se_stt_nap64(nap);
  if(se_execution_enter(turn))return c->error=SE_TARGET;
  se_execution_refresh(c,turn);
 }else if(se_execution_yield_cpu(c,turn))return c->error=SE_TARGET;
 uint64_t elapsed=__atomic_load_n(&turn->process->generation,__ATOMIC_SEQ_CST)-generation;
 int rc=se_crt_return(c,elapsed>1);
 se_stt_note64(elapsed>1);
 return rc;
}
/* The callback is queried while holding the guest turn, before and after the
 * wait: zero certifies no pending completion; any other value (including an
 * unknown/unavailable queue) stops. No guest APC delivery is implemented.
 * In particular, never return WAIT_IO_COMPLETION without executing an APC.
 * A NULL callback keeps alertable waits outside the declared profile. */
typedef int(*SeSleepApcPending64)(void*context);
static inline int se_sleep_ex_profile64(SeCpu*c,SeExecutionTurn*turn,const SeTimeScale64*scale,SeSleepApcPending64 pending,void*context){
 if(!turn||!turn->held||!turn->process)return c->error=SE_TARGET;
 uint32_t alertable=(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(alertable&&(!pending||pending(context)))return c->error=SE_TARGET;
 if(se_execution_sleep_wait64(c,turn,scale))return c->error;
 if(alertable&&pending(context))return c->error=SE_TARGET;
 return se_crt_return(c,0); /* DWORD timeout result, unlike VOID Sleep. */
}
/* Scaled variant multiplies finite guest milliseconds like Sleep. */
static inline int se_sleep_ex_import64_scaled(SeCpu*c,SeExecutionTurn*turn,const SeTimeScale64*scale){
 return se_sleep_ex_profile64(c,turn,scale,NULL,NULL);
}
static inline int se_sleep_ex_import64(SeCpu*c,SeExecutionTurn*turn){
 return se_sleep_ex_import64_scaled(c,turn,(const SeTimeScale64*)0);
}
/* Resolve under the registry gate, then take the policy gate in that order.
 * A pseudo handle uses the EXISTING certified identity callback: never infer
 * identity from a possibly absent/stale TEB. A closed running thread still
 * owns its pseudo handle. At most one non-registry current thread is admitted.
 * On success both gates stay held; this helper never changes policy state. */
static inline int se_thread_policy_lock64(SeCpu*c,SeThreadPolicy*p,SeThreads*t,uint64_t h,unsigned*slot,uint32_t*id){
 uint64_t current=0;
 if(h==SE_CURRENT_THREAD_PSEUDO){
  if(!t->thread_id)return c->error=SE_TARGET;
  current=t->thread_id(t->thread_id_context);
  if(!current||current>UINT32_MAX)return c->error=SE_TARGET;
 }
 pthread_mutex_lock(&t->gate);
 if(h==SE_CURRENT_THREAD_PSEUDO){
  *slot=SE_THREAD_MAX;*id=(uint32_t)current;
  for(unsigned i=0;i<t->count;++i)if(t->objects[i].id==current&&!t->objects[i].finished){*slot=i;break;}
 }else{
  SeThread*q=se_thread_locked(t,h);
  if(!q){pthread_mutex_unlock(&t->gate);return -1;}
  *slot=(unsigned)(q-t->objects);*id=q->id;
 }
 pthread_mutex_lock(&p->gate);
 if(*slot==SE_THREAD_MAX&&p->identity[*slot]&&p->identity[*slot]!=*id){
  pthread_mutex_unlock(&p->gate);pthread_mutex_unlock(&t->gate);return c->error=SE_TARGET;
 }
 return 0;
}
static inline void se_thread_policy_unlock64(SeThreadPolicy*p,SeThreads*t){
 pthread_mutex_unlock(&p->gate);pthread_mutex_unlock(&t->gate);
}
static inline void se_thread_policy_identity64(SeThreadPolicy*p,unsigned slot,uint32_t id){
 if(p->identity[slot]!=id){p->identity[slot]=id;p->affinity[slot]=(UINT64_C(1)<<SE_THREAD_POLICY_CPUS)-1;p->ideal[slot]=0;}
}
static inline int se_thread_affinity_import64(SeCpu*c,SeThreadPolicy*p,SeThreads*t){
 uint64_t h=se_winarg(c,0),mask=se_winarg(c,1);if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 unsigned slot;uint32_t id;int rc=se_thread_policy_lock64(c,p,t,h,&slot,&id);
 if(rc){if(c->error)return c->error;se_win_error(c,6);return se_crt_return(c,0);}
 if(mask>>SE_THREAD_POLICY_CPUS){se_thread_policy_unlock64(p,t);return c->error=SE_TARGET;}
 if(!mask){se_thread_policy_unlock64(p,t);se_win_error(c,87);return se_crt_return(c,0);}
 se_thread_policy_identity64(p,slot,id);uint64_t previous=p->affinity[slot];p->affinity[slot]=mask;
 se_thread_policy_unlock64(p,t);return se_crt_return(c,previous);
}
static inline int se_thread_ideal_processor_import64(SeCpu*c,SeThreadPolicy*p,SeThreads*t){
 uint64_t h=se_winarg(c,0),value=se_winarg(c,1);if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 unsigned slot;uint32_t id;int rc=se_thread_policy_lock64(c,p,t,h,&slot,&id);uint32_t processor=(uint32_t)value;
 if(rc){if(c->error)return c->error;se_win_error(c,6);return se_crt_return(c,UINT32_MAX);}
 if(processor!=SE_MAXIMUM_PROCESSORS&&processor>=SE_THREAD_POLICY_CPUS){se_thread_policy_unlock64(p,t);return c->error=SE_TARGET;}
 se_thread_policy_identity64(p,slot,id);uint32_t previous=p->ideal[slot];
 /* Win64 MAXIMUM_PROCESSORS is 64: query only, not a new ideal processor. */
 if(processor!=SE_MAXIMUM_PROCESSORS)p->ideal[slot]=processor;
 se_thread_policy_unlock64(p,t);return se_crt_return(c,previous);
}
/* SuspendThread/TerminateThread: guest-thread suspension from outside and
 * asynchronous termination are not modeled; explicit stop, state unchanged. */
static inline int se_suspend_thread_import64(SeCpu*c){
 (void)se_winarg(c,0);if(c->error)return c->error;
 return c->error=SE_TARGET;
}
static inline int se_terminate_thread_import64(SeCpu*c){
 (void)se_winarg(c,0);(void)se_winarg(c,1);if(c->error)return c->error;
 return c->error=SE_TARGET;
}
/* UCRT _beginthreadex(security, stack_size, start, arg, initflag, thrdaddr):
 * returns the thread handle; the start routine returns unsigned (exit code). */
static inline int se_beginthreadex_import64(SeCpu*c,SeExecutionTurn*turn,SeGuestThreads*p){
 uint64_t security=se_winarg(c,0),stack=se_winarg(c,1),start=se_winarg(c,2),parameter=se_winarg(c,3),flags=se_winarg(c,4),id_out=se_winarg(c,5);
 if(c->error)return c->error;
 uint64_t handle=se_guest_thread_create_kind(c,turn,p,security,stack,start,parameter,(uint32_t)flags,id_out,0);
 if(c->error)return c->error;
 if(!handle)return c->error=SE_TARGET; /* no invented failure mapping */
 return se_crt_return(c,handle);
}
/* UCRT _endthreadex(retcode)/_endthread(): unwind the guest thread with the
 * given DWORD exit code, like ExitThread (SE_GUEST_THREAD_EXIT). */
static inline int se_endthreadex_import64(SeCpu*c){
 uint64_t code=se_winarg(c,0);if(c->error)return c->error;
 c->r[1]=(uint32_t)code;return c->error=SE_GUEST_THREAD_EXIT;
}
static inline int se_endthread_import64(SeCpu*c){
 (void)se_winarg(c,0);if(c->error)return c->error;
 c->r[1]=0;return c->error=SE_GUEST_THREAD_EXIT;
}
#endif
