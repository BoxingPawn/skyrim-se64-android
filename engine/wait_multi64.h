/* Win64 WaitForMultipleObjects over the existing event/semaphore/thread/mutex
 * registries. The guest execution turn is released across every native poll,
 * exactly like se_execution_wait_import in execution.h. Readiness probing AND
 * acquisition happen inside ONE multi-registry critical section taken in the
 * documented fixed order below, so the decision is all-or-nothing with respect
 * to every registry it touches: no object is consumed unless the whole wait
 * (bWaitAll: every member; bWaitAny: the one selected member) is acquired.
 * Poll interval is 1ms; this is not a Windows kernel scheduler/fairness claim.
 * WAIT_ABANDONED is not modeled: a set member mutex owned by a finished
 * registry thread is an explicit stop, never a fabricated WAIT_ABANDONED. */
#ifndef SE64_WAIT_MULTI64_H
#define SE64_WAIT_MULTI64_H
#include "mutex64.h"
#include "threads.h"
#include "time_scale64.h"
enum{SE_WAIT_MULTI_MAX=64,SE_WAIT_OBJECT0=0,SE_WAIT_TIMEOUT=258};
#define SE_WAIT_FAILED64 UINT32_MAX
enum{SE_WAIT_KIND_NONE=0,SE_WAIT_KIND_EVENT,SE_WAIT_KIND_SEM,SE_WAIT_KIND_THREAD,SE_WAIT_KIND_MUTEX};
static inline int se_wait_slot64(uint64_t h,uint64_t base,uint64_t slots){
 return h>=base&&h<base+16*slots&&!((h-base)%16);
}
static inline int se_wait_classify64(uint64_t h){
 /* Spans cover every generation of every registry (round21:se64-glm-reuse):
  * event/semaphore/thread slots are reused under a new handle generation. */
 if(se_wait_slot64(h,SE_EVENT_BASE,SE_EVENT_SPAN))return SE_WAIT_KIND_EVENT;
 if(se_sem_range(h)&&!((h-SE_SEM_BASE)&7))return SE_WAIT_KIND_SEM;
 if(se_wait_slot64(h,SE_THREAD_BASE,SE_THREAD_SPAN))return SE_WAIT_KIND_THREAD;
 if(se_wait_slot64(h,SE_MUTEX_BASE64,SE_MUTEX_SPAN64))return SE_WAIT_KIND_MUTEX;
 return SE_WAIT_KIND_NONE;
}
/* round21:se64-glm-k32sync2 fixed multi-registry lock order (documented):
 *   events.gate -> sems.gate -> threads.gate -> mutexes.gate
 * A multi-object wait always takes these gates as one group, in exactly this
 * order, and never blocks while holding them. Every single-registry operation
 * elsewhere takes only its OWN gate, so it can never form a cycle with this
 * order. Nothing here may call back into code that takes another gate.
 * Guest memory/registers are never touched while a registry gate is held. */
static inline void se_wait_lock_registries64(SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes){
 pthread_mutex_lock(&events->gate);pthread_mutex_lock(&sems->gate);
 pthread_mutex_lock(&threads->gate);pthread_mutex_lock(&mutexes->gate);
}
static inline void se_wait_unlock_registries64(SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes){
 pthread_mutex_unlock(&mutexes->gate);pthread_mutex_unlock(&threads->gate);
 pthread_mutex_unlock(&sems->gate);pthread_mutex_unlock(&events->gate);
}
/* Read-only satisfaction probe, caller holds the object's registry gate.
 * 1 satisfied, 0 not satisfied, -1 not a live handle. */
static inline int se_wait_ready_locked64(SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes,uint64_t h,uint64_t tid){
 switch(se_wait_classify64(h)){
  case SE_WAIT_KIND_EVENT:{SeEvent*p=se_event_locked(events,h);return p?(__atomic_load_n(&p->signaled,__ATOMIC_ACQUIRE)!=0):-1;}
  case SE_WAIT_KIND_SEM:{SeSemaphore*p=se_sem_locked(sems,h);return p?(__atomic_load_n(&p->count,__ATOMIC_ACQUIRE)>0):-1;}
  case SE_WAIT_KIND_THREAD:{SeThread*p=se_thread_locked(threads,h);return p?(p->finished!=0):-1;}
  default:{SeMutex64*p=se_mutex_locked64(mutexes,h);return p?(!p->depth||p->owner==tid):-1;}
 }
}
/* Consume one satisfied object, caller holds all registry gates (round21).
 * Returns 1 if acquired, 0 if a concurrent lock-free syncfast64 single-waiter
 * consumed it first (never happens when syncfast is OFF). */
static inline int se_wait_consume_locked64(SeEvents*events,SeSemaphores*sems,SeMutexes64*mutexes,uint64_t h,uint64_t tid){
 switch(se_wait_classify64(h)){
  case SE_WAIT_KIND_EVENT:{SeEvent*p=se_event_locked(events,h);if(!p)return 0;if(se64_syncfast_enabled64()&&p->fast_handle==h)return se_event_try_consume64(p);if(!p->manual)p->signaled=0;return 1;}
  case SE_WAIT_KIND_SEM:{SeSemaphore*p=se_sem_locked(sems,h);if(!p)return 0;if(se64_syncfast_enabled64()&&p->fast_handle==h)return se_sem_try_consume64(p);if(!p->count)return 0;--p->count;return 1;}
  case SE_WAIT_KIND_THREAD:return 1; /* satisfied thread handles keep their state */
  default:{SeMutex64*p=se_mutex_locked64(mutexes,h);if(!p)return 0;p->owner=tid;++p->depth;return 1;}
 }
}
static inline void se_wait_rollback_locked64(SeEvents*events,SeSemaphores*sems,SeMutexes64*mutexes,uint64_t h){
 switch(se_wait_classify64(h)){
  case SE_WAIT_KIND_EVENT:{SeEvent*p=se_event_locked(events,h);if(p&&!p->manual){if(se64_syncfast_enabled64()&&p->fast_handle==h)se_event_fast_signal_obj64(p);else p->signaled=1;}break;}
  case SE_WAIT_KIND_SEM:{SeSemaphore*p=se_sem_locked(sems,h);if(p){if(se64_syncfast_enabled64()&&p->fast_handle==h){__atomic_fetch_add(&p->count,1u,__ATOMIC_SEQ_CST);se_sem_fast_wake64(p,1u);}else ++p->count;}break;}
  case SE_WAIT_KIND_THREAD:break;
  default:{SeMutex64*p=se_mutex_locked64(mutexes,h);if(p&&p->depth){--p->depth;if(!p->depth)p->owner=0;}break;}
 }
}
/* WAIT_ABANDONED is outside the profile: stop when a set mutex is owned by a
 * registry thread that already finished. */
static inline int se_wait_abandoned64(SeThreads*threads,SeMutexes64*t,uint64_t tid,const uint64_t*h,unsigned count){
 for(unsigned i=0;i<count;++i){
  if(se_wait_classify64(h[i])!=SE_WAIT_KIND_MUTEX)continue;
  pthread_mutex_lock(&t->gate);SeMutex64*m=se_mutex_locked64(t,h[i]);
  uint64_t owner=m&&m->depth&&m->owner!=tid?m->owner:0;pthread_mutex_unlock(&t->gate);
  if(!owner)continue;
  pthread_mutex_lock(&threads->gate);
  for(unsigned j=0;j<threads->count;++j)
   if(threads->objects[j].id==(uint32_t)owner&&threads->objects[j].finished){pthread_mutex_unlock(&threads->gate);return 1;}
  pthread_mutex_unlock(&threads->gate);
 }
 return 0;
}
/* One all-or-nothing decision+acquisition pass inside the multi-registry
 * critical section (round21:se64-glm-k32sync2). Returns 1 when the wait is
 * satisfied and everything it needs has been acquired, 0 when it must keep
 * waiting (in which case NOTHING was consumed), -1 for a dead member handle
 * or a mutex recursion overflow (also consumes nothing: the overflow is
 * pre-checked before any object is taken). */
static inline int se_wait_attempt64(SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes,const uint64_t*handles,unsigned count,int wait_all,uint64_t tid,unsigned*picked){
 int satisfied=wait_all,failed=0;unsigned pick=0;
 se_wait_lock_registries64(events,sems,threads,mutexes);
 for(unsigned i=0;i<count;++i){
  int ready=se_wait_ready_locked64(events,sems,threads,mutexes,handles[i],tid);
  if(ready<0){failed=1;satisfied=0;break;}
  if(!ready){satisfied=0;if(wait_all)break;continue;}
  if(!wait_all){pick=i;satisfied=1;break;}
 }
 if(satisfied){
  unsigned first=wait_all?0:pick,last=wait_all?count:pick+1;
  for(unsigned i=first;i<last;++i){ /* pre-check: no partial consumption on overflow */
   if(se_wait_classify64(handles[i])==SE_WAIT_KIND_MUTEX){
    SeMutex64*p=se_mutex_locked64(mutexes,handles[i]);
    if(p&&p->owner==tid&&p->depth==UINT32_MAX){failed=1;satisfied=0;break;}
   }
  }
  if(satisfied){
   for(unsigned i=first;i<last;++i){
    if(!se_wait_consume_locked64(events,sems,mutexes,handles[i],tid)){
     while(i>first){--i;se_wait_rollback_locked64(events,sems,mutexes,handles[i]);}
     satisfied=0;break;
    }
   }
  }
 }
 se_wait_unlock_registries64(events,sems,threads,mutexes);
 if(satisfied&&picked)*picked=pick;
 return failed?-1:satisfied;
}
static inline int se_wait_deadline64(uint32_t ms,struct timespec*end){
 if(!ms||ms==UINT32_MAX)return 0;
 if(clock_gettime(CLOCK_MONOTONIC,end))return 1;
 end->tv_sec+=ms/1000;end->tv_nsec+=(long)(ms%1000)*1000000;
 if(end->tv_nsec>=1000000000){++end->tv_sec;end->tv_nsec-=1000000000;}
 return 0;
}
/* WaitForMultipleObjects(nCount, lpHandles, bWaitAll, dwMilliseconds): Win64
 * argument order RCX=nCount, RDX=lpHandles, R8=bWaitAll, R9=dwMilliseconds
 * (se64-glm-k32sema: was modelled lpHandles-first, which swapped the first two
 * guest arguments on every armed call). DWORD arguments are narrowed; the
 * handle array is copied out of guest memory while the turn is held, so no
 * borrowed guest pointer survives a native poll. */
static inline int se_execution_wait_multi_import64_scaled(SeCpu*c,SeExecutionTurn*turn,SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes,const SeTimeScale64*scale){
 if(!turn||!turn->held||!turn->process)return c->error=SE_TARGET;
 uint64_t count64=se_winarg(c,0),array=se_winarg(c,1),all64=se_winarg(c,2),ms64=se_winarg(c,3);
 if(c->error)return c->error;
 uint32_t count=(uint32_t)count64,ms=(uint32_t)ms64;int wait_all=(uint32_t)all64!=0;
 /* Dilate finite timeouts to match the scaled clocks; 0 (poll) and INFINITE
  * keep their exact unscaled semantics. */
 ms=se_time_scale_timeout_dword64(scale,ms);
 /* nCount outside 1..MAXIMUM_WAIT_OBJECTS is the documented WAIT_FAILED path. */
 if(!count||count>SE_WAIT_MULTI_MAX){se_win_error(c,87);return se_crt_return(c,SE_WAIT_FAILED64);}
 if(!se_ptr(c,array,(size_t)count*8,0))return c->error;
 uint64_t handles[SE_WAIT_MULTI_MAX];
 for(unsigned i=0;i<count;++i){handles[i]=se_load(c,array+8*i,8);if(c->error)return c->error;}
 uint64_t tid=0;
 for(unsigned i=0;i<count;++i){
  if(se_wait_classify64(handles[i])==SE_WAIT_KIND_NONE){se_win_error(c,6);return se_crt_return(c,SE_WAIT_FAILED64);}
 }
 if(count>1&&wait_all)for(unsigned i=0;i<count;++i)for(unsigned j=i+1;j<count;++j)
  if(handles[i]==handles[j])return c->error=SE_TARGET; /* duplicate + WAIT_ALL: undefined in Win32 */
 for(unsigned i=0;i<count;++i)if(se_wait_classify64(handles[i])==SE_WAIT_KIND_MUTEX){
  if(se_mutex_thread_id64(c,mutexes,&tid))return c->error;break;
 }
 if(se_wait_abandoned64(threads,mutexes,tid,handles,count))return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error; /* validate the return slot before native waits */
 struct timespec end;int have_end=ms&&ms!=UINT32_MAX;
 if(have_end&&se_wait_deadline64(ms,&end))return c->error=SE_TARGET;
 for(;;){
  if(se_execution_leave(turn))return c->error=SE_TARGET;
  unsigned pick=0;
  int attempt=se_wait_attempt64(events,sems,threads,mutexes,handles,count,wait_all,tid,&pick);
  if(attempt>0)se_execution_boost_next(turn);
  if(attempt>0&&se_execution_enter(turn))return c->error=SE_TARGET;
  if(attempt>0){
   se_execution_refresh(c,turn);
   return se_crt_return(c,wait_all?SE_WAIT_OBJECT0:(uint32_t)(SE_WAIT_OBJECT0+pick));
  }
  if(attempt<0){
   if(se_execution_enter(turn))return c->error=SE_TARGET;
   se_execution_refresh(c,turn);
   se_win_error(c,6);
   return se_crt_return(c,SE_WAIT_FAILED64);
  }
  /* Unsatisfied: sleep outside the turn, then re-probe. */
  int rc=0;
  if(!ms)rc=1; /* zero timeout: single poll, WAIT_TIMEOUT */
  else if(ms==UINT32_MAX){struct timespec idle={0,1000000};while(nanosleep(&idle,&idle))if(errno!=EINTR){rc=-1;break;}idle.tv_nsec=1000000;}
  else{
   struct timespec now;
   if(clock_gettime(CLOCK_MONOTONIC,&now))rc=-1;
   else if(now.tv_sec>end.tv_sec||(now.tv_sec==end.tv_sec&&now.tv_nsec>=end.tv_nsec))rc=1;
   else{struct timespec idle={0,1000000};while(nanosleep(&idle,&idle))if(errno!=EINTR){rc=-1;break;}idle.tv_nsec=1000000;}
  }
  if(se_execution_enter(turn))return c->error=SE_TARGET;
  se_execution_refresh(c,turn);
  if(rc<0)return c->error=SE_TARGET;
  if(rc>0)return se_crt_return(c,SE_WAIT_TIMEOUT);
 }
}
static inline int se_execution_wait_multi_import64(SeCpu*c,SeExecutionTurn*turn,SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes){
 return se_execution_wait_multi_import64_scaled(c,turn,events,sems,threads,mutexes,(const SeTimeScale64*)0);
}
/* Turn-free WaitForMultipleObjects (R21 par3 step 2): caller proved se64_nt_tf_ctx64
 * (parallel-NT direct import, nesting 0). Identical all-or-nothing attempt loop and
 * argument validation as the scaled variant, with the tf block protocol instead of
 * turn leave/enter around each attempt: a lazily-held turn is dropped for the probe and
 * the 1ms idle nap (never sleep holding it) and re-taken for the result. No
 * boost_next: without the turn there is no FIFO ticket to boost. UNSCALED timeout. */
static inline int se_wait_multi_tf64(SeCpu*c,SeExecutionTurn*turn,SeEvents*events,SeSemaphores*sems,SeThreads*threads,SeMutexes64*mutexes){
 if(!turn||!turn->process)return c->error=SE_TARGET;
 uint64_t count64=se_winarg(c,0),array=se_winarg(c,1),all64=se_winarg(c,2),ms64=se_winarg(c,3);
 if(c->error)return c->error;
 uint32_t count=(uint32_t)count64,ms=(uint32_t)ms64;int wait_all=(uint32_t)all64!=0;
 if(!count||count>SE_WAIT_MULTI_MAX){se_win_error(c,87);return se_crt_return(c,SE_WAIT_FAILED64);}
 if(!se_ptr(c,array,(size_t)count*8,0))return c->error;
 uint64_t handles[SE_WAIT_MULTI_MAX];
 for(unsigned i=0;i<count;++i){handles[i]=se_load(c,array+8*i,8);if(c->error)return c->error;}
 uint64_t tid=0;
 for(unsigned i=0;i<count;++i){
  if(se_wait_classify64(handles[i])==SE_WAIT_KIND_NONE){se_win_error(c,6);return se_crt_return(c,SE_WAIT_FAILED64);}
 }
 if(count>1&&wait_all)for(unsigned i=0;i<count;++i)for(unsigned j=i+1;j<count;++j)
  if(handles[i]==handles[j])return c->error=SE_TARGET; /* duplicate + WAIT_ALL: undefined in Win32 */
 for(unsigned i=0;i<count;++i)if(se_wait_classify64(handles[i])==SE_WAIT_KIND_MUTEX){
  if(se_mutex_thread_id64(c,mutexes,&tid))return c->error;break;
 }
 if(se_wait_abandoned64(threads,mutexes,tid,handles,count))return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error; /* validate the return slot before native waits */
 struct timespec end;int have_end=ms&&ms!=UINT32_MAX;
 if(have_end&&se_wait_deadline64(ms,&end))return c->error=SE_TARGET;
 for(;;){
  int dropped=se64_nt_tf_block64(c);
  unsigned pick=0;
  int attempt=se_wait_attempt64(events,sems,threads,mutexes,handles,count,wait_all,tid,&pick);
  if(se64_nt_tf_unblock_lazy64(c,&dropped)&&!c->error)c->error=SE_TARGET;
  if(dropped)se_execution_refresh(c,turn); /* re-held only (turn4 'u' skip clears dropped) */
  if(attempt>0)return se_crt_return(c,wait_all?SE_WAIT_OBJECT0:(uint32_t)(SE_WAIT_OBJECT0+pick));
  if(attempt<0){
   se_win_error(c,6);
   return se_crt_return(c,SE_WAIT_FAILED64);
  }
  /* Unsatisfied: nap holding nothing, then re-probe. */
  int rc=0;
  if(!ms)rc=1; /* zero timeout: single poll, WAIT_TIMEOUT */
  else if(ms==UINT32_MAX){struct timespec idle={0,1000000};while(nanosleep(&idle,&idle))if(errno!=EINTR){rc=-1;break;}idle.tv_nsec=1000000;}
  else{
   struct timespec now;
   if(clock_gettime(CLOCK_MONOTONIC,&now))rc=-1;
   else if(now.tv_sec>end.tv_sec||(now.tv_sec==end.tv_sec&&now.tv_nsec>=end.tv_nsec))rc=1;
   else{struct timespec idle={0,1000000};while(nanosleep(&idle,&idle))if(errno!=EINTR){rc=-1;break;}idle.tv_nsec=1000000;}
  }
  if(rc<0)return c->error=SE_TARGET;
  if(rc>0)return se_crt_return(c,SE_WAIT_TIMEOUT);
 }
}
#endif
