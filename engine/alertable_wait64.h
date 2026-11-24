/* Alertable SleepEx / WaitForSingleObjectEx / WaitForMultipleObjectsEx.
 * Cooperative guest turn is dropped for each native poll (1 ms), reacquired
 * and mappings refreshed before any guest callback. APCs are never dispatched
 * by nonalertable waits. Return 192 only after at least one actual guest APC
 * callback returned. Wait-all reuses the atomic registry transaction.
 * Poll granularity is a scheduling profile, not Windows timer fidelity. */
#ifndef SE64_ALERTABLE_WAIT64_H
#define SE64_ALERTABLE_WAIT64_H
#include "apc64.h"
#include "wait_multi64.h"
static inline int se_alertable_wait_core64(SeCpu*c,SeExecutionTurn*turn,SeApc64*apcs,
 SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes,
 const uint64_t*handles,unsigned count,int all,uint32_t ms,int alertable,int sleep,
 const SeTimeScale64*scale,uint32_t*out){
 if(c->error)return c->error;
 if(!turn||!turn->held||!turn->process)return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(!sleep&&(!events||!sems||!threads||!mutexes))return c->error=SE_TARGET;
 uint64_t tid=0;
 if(alertable){uint64_t id;if(se_apc_owner64(c,apcs,&id))return c->error;}
 if(!sleep){
  for(unsigned i=0;i<count;++i){
   if(se_wait_classify64(handles[i])==SE_WAIT_KIND_NONE){if(se_apc_win_error64(c,6))return c->error;*out=SE_WAIT_FAILED64;return SE_OK;}
   for(unsigned j=0;j<i;++j)if(handles[i]==handles[j])return c->error=SE_TARGET;
   if(se_wait_classify64(handles[i])==SE_WAIT_KIND_MUTEX&&!tid&&se_mutex_thread_id64(c,mutexes,&tid))return c->error;
  }
  if(se_wait_abandoned64(threads,mutexes,tid,handles,count))return c->error=SE_TARGET;
 }
 ms=se_time_scale_timeout_dword64(scale,ms);
 struct timespec end={0};if(se_wait_deadline64(ms,&end))return c->error=SE_TARGET;
 for(;;){
  if(alertable){unsigned delivered;if(se_apc_dispatch64(c,apcs,&delivered))return c->error;
   if(delivered){*out=SE_WAIT_IO_COMPLETION64;return SE_OK;}}
  if(se_execution_leave(turn))return c->error=SE_TARGET;
  unsigned pick=0;int attempt=sleep?0:se_wait_attempt64(events,sems,threads,mutexes,handles,count,all,tid,&pick);
  int expired=!ms,failed=0;
  if(!attempt&&ms&&ms!=UINT32_MAX){struct timespec now;if(clock_gettime(CLOCK_MONOTONIC,&now))failed=1;
   else expired=now.tv_sec>end.tv_sec||(now.tv_sec==end.tv_sec&&now.tv_nsec>=end.tv_nsec);}
  if(!attempt&&!failed&&!expired){struct timespec pause={0,1000000};while(nanosleep(&pause,&pause))if(errno!=EINTR){failed=1;break;}}
  else if(sleep&&!ms)sched_yield();
  if(attempt>0)se_execution_boost_next(turn);
  if(se_execution_enter(turn))return c->error=SE_TARGET;
  se_execution_refresh(c,turn);
  if(failed)return c->error=SE_TARGET;
  if(attempt<0){if(se_apc_win_error64(c,6))return c->error;*out=SE_WAIT_FAILED64;return SE_OK;}
  if(attempt>0){*out=all?0:pick;return SE_OK;}
  /* A timeout may race an arrival. Check once more with the turn held before
   * returning; never turn a queued callback into a fictitious timeout. */
  if(expired){
   if(alertable){unsigned delivered;if(se_apc_dispatch64(c,apcs,&delivered))return c->error;
    if(delivered){*out=SE_WAIT_IO_COMPLETION64;return SE_OK;}}
   *out=sleep?0:SE_WAIT_TIMEOUT;return SE_OK;
  }
 }
}
static inline int se_sleep_ex_apc_import64(SeCpu*c,SeExecutionTurn*turn,SeApc64*apcs,const SeTimeScale64*scale){
 uint32_t ms=(uint32_t)se_winarg(c,0),alertable=(uint32_t)se_winarg(c,1),result;
 if(c->error)return c->error;
 if(se_alertable_wait_core64(c,turn,apcs,NULL,NULL,NULL,NULL,NULL,0,0,ms,alertable!=0,1,scale,&result))return c->error;
 return se_crt_return(c,result);
}
static inline int se_wait_single_ex_apc_import64(SeCpu*c,SeExecutionTurn*turn,SeApc64*apcs,
 SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes,const SeTimeScale64*scale){
 uint64_t handle=se_winarg(c,0);uint32_t ms=(uint32_t)se_winarg(c,1),alertable=(uint32_t)se_winarg(c,2),result;
 if(c->error)return c->error;
 if(se_alertable_wait_core64(c,turn,apcs,events,sems,threads,mutexes,&handle,1,0,ms,alertable!=0,0,scale,&result))return c->error;
 return se_crt_return(c,result);
}
static inline int se_wait_multi_ex_apc_import64(SeCpu*c,SeExecutionTurn*turn,SeApc64*apcs,
 SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes,const SeTimeScale64*scale){
 uint32_t count=(uint32_t)se_winarg(c,0),all=(uint32_t)se_winarg(c,2),ms=(uint32_t)se_winarg(c,3),alertable=(uint32_t)se_winarg(c,4),result;
 uint64_t array=se_winarg(c,1),handles[SE_WAIT_MULTI_MAX];if(c->error)return c->error;
 if(!turn||!turn->held||!turn->process)return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(!count||count>SE_WAIT_MULTI_MAX){if(se_apc_win_error64(c,87))return c->error;return se_crt_return(c,SE_WAIT_FAILED64);}
 if(!se_ptr(c,array,(size_t)count*8,0))return c->error;
 for(unsigned i=0;i<count;++i){handles[i]=se_load(c,array+8*i,8);if(c->error)return c->error;}
 if(se_alertable_wait_core64(c,turn,apcs,events,sems,threads,mutexes,handles,count,all!=0,ms,alertable!=0,0,scale,&result))return c->error;
 return se_crt_return(c,result);
}
#endif
