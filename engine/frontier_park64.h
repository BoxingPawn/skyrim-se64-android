/* Opt-in diagnostic only: keep an unknown-dispatch child stopped forever.
 * No guest return, completion, fault publication, scheduler or boot claim.
 * Caller must invoke ONLY from the unresolved dispatch default, under its
 * execution turn. Production lifetime ends by the diagnostic process _exit.
 */
#ifndef SE64_FRONTIER_PARK64_H
#define SE64_FRONTIER_PARK64_H
#include "execution.h"
#include <unistd.h>
enum { SE_FRONTIER_UNKNOWN_DISPATCH64=0x554e4b44, SE_FRONTIER_PARK_MAX64=64 };
typedef struct {
 SeCpu cpu;
 uint64_t target,callsite,return_pc,thread_id;
 unsigned parked;
} SeFrontierStop64;
typedef struct {
 pthread_mutex_t gate;
 pthread_cond_t changed;
 SeExecution *execution;
 SeExecutionTurn *main_turn;
 unsigned enabled,count;
 SeFrontierStop64 slots[SE_FRONTIER_PARK_MAX64];
#ifdef SE64_FRONTIER_PARK_TEST_SHUTDOWN
 unsigned test_shutdown,test_wakeups;
#endif
} SeFrontierParks64;
static inline int se_frontier_parks_setup64(SeFrontierParks64*p,
 SeExecution*execution,SeExecutionTurn*main_turn,unsigned enabled){
 if(!p||!execution||!main_turn||main_turn->process!=execution||enabled>1)return EINVAL;
 memset(p,0,sizeof(*p));p->execution=execution;p->main_turn=main_turn;p->enabled=enabled;
 int rc=pthread_mutex_init(&p->gate,NULL);if(rc)return rc;
 rc=pthread_cond_init(&p->changed,NULL);if(rc)pthread_mutex_destroy(&p->gate);
 return rc;
}
/* Returns 0 only when this is not an eligible diagnostic child stop. An
 * accepted park never returns, never clears c->error and never unwinds the
 * guest callback. The separate origin discriminant is not inferred from
 * SE_TARGET: unsupported providers/instructions must retain fail-stop. */
static inline int se_frontier_park_unknown64(SeFrontierParks64*p,SeCpu*c,
 unsigned origin,unsigned slot,uint64_t target,uint64_t callsite,
 uint64_t return_pc,uint64_t thread_id){
 SeExecutionTurn*turn=c?c->execution_context:NULL;
 if(!p||!c||!p->enabled||origin!=SE_FRONTIER_UNKNOWN_DISPATCH64||
    c->error!=SE_TARGET||!turn||!turn->held||turn==p->main_turn||
    turn->process!=p->execution||slot>=SE_FRONTIER_PARK_MAX64)return 0;
 if(pthread_mutex_lock(&p->gate))_exit(92);
 if(p->slots[slot].parked){pthread_mutex_unlock(&p->gate);return 0;}
 SeFrontierStop64*s=&p->slots[slot];s->cpu=*c;s->target=target;
 s->callsite=callsite;s->return_pc=return_pc;s->thread_id=thread_id;
 if(se_execution_leave(turn))_exit(92);
 s->parked=1;++p->count;
 if(pthread_cond_broadcast(&p->changed))_exit(92);
 for(;;){
#ifdef SE64_FRONTIER_PARK_TEST_SHUTDOWN
  /* Synthetic raw-pthread tests only; never a production guest resume. */
  if(p->test_shutdown){pthread_mutex_unlock(&p->gate);pthread_exit(NULL);}
#endif
  if(pthread_cond_wait(&p->changed,&p->gate))_exit(92);
#ifdef SE64_FRONTIER_PARK_TEST_SHUTDOWN
  ++p->test_wakeups;
  if(pthread_cond_broadcast(&p->changed))_exit(92);
#endif
 }
}
#endif
