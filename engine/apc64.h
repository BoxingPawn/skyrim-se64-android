/* Growable process-local ordinary user APCs. Host mutex protects queue state;
 * callbacks run only on their certified guest owner with the execution turn
 * held, and never under this mutex. Completed I/O uses the same FIFO as user
 * APCs. FIFO order is completion/enqueue order; a reserved synchronous I/O is
 * not deliverable until committed. Timer production, special APCs, remote
 * processes and pre-thread-start delivery are outside this profile.
 * Sources: Microsoft QueueUserAPC, SleepEx, FileIOCompletionRoutine docs. */
#ifndef SE64_APC64_H
#define SE64_APC64_H
#include "guest_callback64.h"
#include "threads.h"
#include "execution.h"
enum{SE_APC_CAP64=256,SE_APC_DEAD64=SE_THREAD_MAX+1,SE_WAIT_IO_COMPLETION64=192};
typedef struct{uint64_t owner,routine,args[3],sequence;unsigned state;}SeApcEntry64;
typedef struct{
 pthread_mutex_t gate;SeApcEntry64 initial[SE_APC_CAP64],*entries;unsigned count,capacity;
 uint64_t sequence,initial_dead[SE_APC_DEAD64],*dead;unsigned dead_count,dead_capacity;
 uint64_t(*thread_id)(void*);void*context;
}SeApc64;
static inline int se_apc_setup64(SeApc64*p,uint64_t(*id)(void*),void*context){
 memset(p,0,sizeof(*p));p->thread_id=id;p->context=context;p->entries=p->initial;p->capacity=SE_APC_CAP64;p->dead=p->initial_dead;p->dead_capacity=SE_APC_DEAD64;return pthread_mutex_init(&p->gate,NULL);
}
static inline int se_apc_destroy64(SeApc64*p){
 int rc=pthread_mutex_destroy(&p->gate);if(rc)return rc;
 if(p->entries!=p->initial)free(p->entries);p->entries=p->initial;p->capacity=SE_APC_CAP64;
 if(p->dead!=p->initial_dead)free(p->dead);p->dead=p->initial_dead;p->dead_capacity=SE_APC_DEAD64;
 return 0;
}
/* Error returns must validate TEB.LastError before changing its CPU mirror. */
static inline int se_apc_win_error64(SeCpu*c,uint32_t error){
 if(c->gs_base&&(c->gs_base>UINT64_MAX-0x68||!se_ptr(c,c->gs_base+0x68,4,1)))return c->error=SE_MEMORY;
 se_win_error(c,error);return c->error;
}
static inline int se_apc_owner64(SeCpu*c,SeApc64*p,uint64_t*out){
 if(!p||!p->thread_id)return c->error=SE_TARGET;
 *out=p->thread_id(p->context);if(!*out||*out>UINT32_MAX)return c->error=SE_TARGET;return SE_OK;
}
/* Reserve before touching guest buffers/files; failure consumes no capacity.
 * -1 is a closed owner; -2 is an explicit profile capacity/sequence stop. */
static inline int se_apc_reserve64(SeApc64*p,uint64_t owner,uint64_t routine){
 if(!owner||owner>UINT32_MAX||!routine)return -2;
 pthread_mutex_lock(&p->gate);
 for(unsigned i=0;i<p->dead_count;++i)if(p->dead[i]==owner){pthread_mutex_unlock(&p->gate);return -1;}
 if(p->sequence>UINT64_MAX-p->count-1){pthread_mutex_unlock(&p->gate);return -2;}
 /* Slots are integer tokens, not pointers: growth under the gate preserves
  * reservations held by I/O producers while callbacks run outside the gate. */
 if(p->count==p->capacity){
  if(p->capacity>(unsigned)INT_MAX/2){pthread_mutex_unlock(&p->gate);return -2;}
  unsigned capacity=p->capacity*2;SeApcEntry64*next=calloc(capacity,sizeof*next);
  if(!next){pthread_mutex_unlock(&p->gate);return -2;}
  memcpy(next,p->entries,p->capacity*sizeof*next);
  if(p->entries!=p->initial)free(p->entries);p->entries=next;p->capacity=capacity;
 }
 unsigned i=0;while(i<p->capacity&&p->entries[i].state)++i;
 p->entries[i]=(SeApcEntry64){.owner=owner,.routine=routine,.state=1};++p->count;
 pthread_mutex_unlock(&p->gate);return (int)i;
}
static inline void se_apc_cancel64(SeApc64*p,unsigned slot){
 pthread_mutex_lock(&p->gate);if(p->entries[slot].state){p->entries[slot].state=0;--p->count;}pthread_mutex_unlock(&p->gate);
}
/* The reservation is owned exclusively by its producer, which commits once.
 * Sequence exhaustion is preflighted by reserve; outstanding reservations are
 * bounded, so commit also rejects wrap instead of silently reordering. */
static inline int se_apc_commit64(SeCpu*c,SeApc64*p,unsigned slot,const uint64_t args[3]){
 pthread_mutex_lock(&p->gate);SeApcEntry64*e=&p->entries[slot];
 if(e->state!=1||p->sequence==UINT64_MAX){pthread_mutex_unlock(&p->gate);return c->error=SE_TARGET;}
 memcpy(e->args,args,sizeof(e->args));e->sequence=++p->sequence;e->state=2;
 pthread_mutex_unlock(&p->gate);return SE_OK;
}
static inline int se_apc_queue64(SeCpu*c,SeApc64*p,uint64_t owner,uint64_t routine,const uint64_t args[3]){
 int slot=se_apc_reserve64(p,owner,routine);if(slot<0)return c->error=SE_TARGET;
 return se_apc_commit64(c,p,(unsigned)slot,args);
}
/* Pop FIFO for THIS thread only. Preflight before dequeue, so unsupported
 * frames do not discard a completion. A failing callback was already issued
 * and is never replayed; its remaining queue is retained for diagnostics. */
static inline int se_apc_dispatch64(SeCpu*c,SeApc64*p,unsigned*delivered){
 if(c->error)return c->error;
 SeExecutionTurn*turn=c->execution_context;
 if(!turn||!turn->held||!turn->process)return c->error=SE_TARGET;
 uint64_t owner;if(se_apc_owner64(c,p,&owner))return c->error;*delivered=0;
 for(;;){
  pthread_mutex_lock(&p->gate);unsigned slot=UINT_MAX;uint64_t seq=UINT64_MAX;
  for(unsigned i=0;i<p->capacity;++i){SeApcEntry64*e=&p->entries[i];if(e->state==2&&e->owner==owner&&e->sequence<=seq){seq=e->sequence;slot=i;}}
  pthread_mutex_unlock(&p->gate);if(slot==UINT_MAX)return SE_OK;
  if(se_guest_callback_preflight64(c))return c->error;
  if(c->steps>=c->step_limit)return c->error=SE_STEPS;
  /* Only the certified owner dequeues this queue. Producers can append while
   * the gate is dropped but cannot change an already ready entry. */
  pthread_mutex_lock(&p->gate);SeApcEntry64 entry=p->entries[slot];
  if(entry.state!=2||entry.owner!=owner){pthread_mutex_unlock(&p->gate);return c->error=SE_TARGET;}
  p->entries[slot].state=0;--p->count;pthread_mutex_unlock(&p->gate);
  ++c->steps;
  if(se_guest_callback64(c,entry.routine,entry.args))return c->error;
  ++*delivered;
 }
}
/* Called on orderly exit before publishing the native thread as finished.
 * Windows discards pending APCs on exit. It never executes them as cleanup. */
static inline int se_apc_close_owner64(SeCpu*c,SeApc64*p,uint64_t owner){
 if(!owner||owner>UINT32_MAX)return c->error=SE_TARGET;
 pthread_mutex_lock(&p->gate);
 for(unsigned i=0;i<p->dead_count;++i)if(p->dead[i]==owner){pthread_mutex_unlock(&p->gate);return SE_OK;}
 /* IDs are monotonic across reusable thread slots: this set tracks lifetime
  * exits, not just simultaneously live threads. Grow before marking an owner. */
 if(p->dead_count==p->dead_capacity){
  if(p->dead_capacity>UINT_MAX/2){pthread_mutex_unlock(&p->gate);return c->error=SE_TARGET;}
  unsigned capacity=p->dead_capacity*2;uint64_t*next=calloc(capacity,sizeof*next);
  if(!next){pthread_mutex_unlock(&p->gate);return c->error=SE_MEMORY;}
  memcpy(next,p->dead,p->dead_count*sizeof*next);
  if(p->dead!=p->initial_dead)free(p->dead);p->dead=next;p->dead_capacity=capacity;
 }
 p->dead[p->dead_count++]=owner;
 for(unsigned i=0;i<p->capacity;++i)if(p->entries[i].state&&p->entries[i].owner==owner){p->entries[i].state=0;--p->count;}
 pthread_mutex_unlock(&p->gate);return SE_OK;
}
/* No named QueueUserAPC import exists in the pinned main image. This typed
 * entry is available for a separately verified dynamic resolver. Rights are
 * the existing owned-thread-handle profile; external handles stay invalid. */
static inline int se_queue_user_apc_import64(SeCpu*c,SeApc64*p,SeThreads*t){
 uint64_t routine=se_winarg(c,0),handle=se_winarg(c,1),data=se_winarg(c,2),owner=0;
 if(c->error)return c->error;
 if(!routine||!p||!t)return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(handle==SE_CURRENT_THREAD_PSEUDO){if(se_apc_owner64(c,p,&owner))return c->error;}
 else{pthread_mutex_lock(&t->gate);SeThread*th=se_thread_locked(t,handle);
  if(!th){pthread_mutex_unlock(&t->gate);if(se_apc_win_error64(c,6))return c->error;return se_crt_return(c,0);}
  if(th->finished){pthread_mutex_unlock(&t->gate);if(se_apc_win_error64(c,31))return c->error;return se_crt_return(c,0);}
  if(th->suspended){pthread_mutex_unlock(&t->gate);return c->error=SE_TARGET;} /* pre-start APC delivery not modeled */
  owner=th->id;pthread_mutex_unlock(&t->gate);
 }
 int slot=se_apc_reserve64(p,owner,routine);
 if(slot==-1){if(se_apc_win_error64(c,31))return c->error;return se_crt_return(c,0);}
 if(slot<0)return c->error=SE_TARGET;
 const uint64_t args[3]={data,0,0};if(se_apc_commit64(c,p,(unsigned)slot,args))return c->error;
 return se_crt_return(c,1);
}
#endif
