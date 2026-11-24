/* Opt-in preemption at post-prefix clock queries. Sample the clock AFTER
 * reacquiring the turn: no stale timestamp or fabricated clock increment.
 * No guest pointer may be borrowed across this point. The provider, ABI,
 * clock source, anchors, divisor and DWORD wrap remain unchanged.
 */
#ifndef SE64_TIME_QUERY_YIELD64_H
#define SE64_TIME_QUERY_YIELD64_H
#include "execution.h"
static inline int se_time_query_target64(uint64_t target){
 switch(target){
 case UINT64_C(0x70010003b0): /* QueryPerformanceCounter */
 case UINT64_C(0x7001001540): /* MSVCP _Query_perf_counter */
 case UINT64_C(0x7001000830): /* GetTickCount */
 case UINT64_C(0x7001000670): /* GetTickCount64 */
 case UINT64_C(0x70010024f0): /* timeGetTime */
 case UINT64_C(0x7001000870): /* GetSystemTimeAsFileTime */
  return 1;
 default:return 0; /* Frequency queries are constant and are not spin clocks. */
 }
}
static inline int se_time_query_yield_enabled64(void){
 static int enabled=-1;int value=__atomic_load_n(&enabled,__ATOMIC_ACQUIRE);
 if(value<0){const char*v=getenv("SE64_TIME_QUERY_YIELD");int parsed=v&&v[0]=='1'&&!v[1],expected=-1;
  __atomic_compare_exchange_n(&enabled,&expected,parsed,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
  value=__atomic_load_n(&enabled,__ATOMIC_ACQUIRE);}
 return value;
}
static inline int se_time_query_point64(SeCpu*c,int after_prefix,uint64_t target){
 if(!after_prefix||!se_time_query_target64(target)||!se_time_query_yield_enabled64())return SE_OK;
 if(!c)return SE_TARGET;
 if(c->error)return c->error;
 SeExecutionTurn*t=c->execution_context;
 if(!t||!t->held||!t->process)return c->error=SE_TARGET;
 /* Parallel guest code already releases the import bracket after each call.
  * Nested import providers must not be preempted in the middle of a provider. */
 if(t->parallel)return SE_OK;
 SeExecution*p=t->process;
 if(!__atomic_load_n(&p->waiters,__ATOMIC_SEQ_CST))return SE_OK;
 uint64_t generation=__atomic_load_n(&p->generation,__ATOMIC_SEQ_CST);
 if(se_execution_leave(t))return c->error=SE_TARGET;
 /* A queued guest must actually acquire before this caller queues again,
  * even with opt-in priority admission. Wait on the queue condition, never
  * spin/sleep for an arbitrary interval. No queued guest can withdraw its
  * ticket. FIFO admission bounds the caller by the preexisting tickets;
  * priority mode retains execution.h's four-second starvation promotion.
  * As with every cooperative safepoint, holders must eventually yield. */
 int rc=pthread_mutex_lock(&p->queue);
 if(rc)return c->error=SE_TARGET;
 ++p->served_watchers; /* waiter_mode 1: this non-queued waiter still needs the admission broadcast */
 while(__atomic_load_n(&p->generation,__ATOMIC_SEQ_CST)==generation&&!rc)
  rc=pthread_cond_wait(&p->served,&p->queue);
 --p->served_watchers;
 pthread_mutex_unlock(&p->queue);
 if(rc||se_execution_enter(t))return c->error=SE_TARGET;
 se_execution_refresh(c,t);
 return SE_OK;
}
#endif
