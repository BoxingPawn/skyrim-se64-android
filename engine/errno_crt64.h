/* Typed route helpers for the _errno import (api-ms-win-crt-runtime-l1-1-0.dll
 * thunk 0x7001001960). The dispatch glue previously selected the per-thread
 * UCRT errno cell inline; this header holds that selection as a typed helper.
 * Main keeps the process CRT cell; each guest worker slot i owns one 64-byte
 * cell in a single shared page at the declared base, mapped lazily into the
 * calling worker's own space exactly once per process. Out-of-table or unheld
 * workers are explicit stops; nothing else in the CPU state is touched. */
#ifndef SE64_ERRNO_CRT64_H
#define SE64_ERRNO_CRT64_H
#include "crt.h"
#include "heap64.h"
#include "guest_threads.h"
#include "nt_turnfree_ctx64.h" /* parallel-aware gate (phase 5.2): the ready path never
                                 * touches the turn protocol (see the pick below) */
typedef struct{SeCrt*process;SeExecutionTurn*main_turn;SeGuestThreads*threads;int*ready;uint8_t*cells;uint64_t cells_bytes;uint64_t page_base;}SeErrnoCrt64;
/* Cell selection exactly as the previous inline glue: out starts as the
 * process CRT (main turn keeps it), a worker's slot index is looked up in the
 * shared thread table, and the shared errno page is mapped on first use.
 * Turn-free capable (R21 par3 step 3): the map is performed ONCE at NT arming
 * (se64_import_errno_arm64, right after se64_nt_arm64 while main still holds the
 * turn; every guest turn shares guest_threads.space), so the *ready path never
 * needs the turn: it only reads the slot table for this CPU's OWN turn pointer
 * (slot addresses are stable for the process lifetime) and writes caller-local
 * state. The *lazy* map branch still requires the held turn exactly as before -
 * before arming everything is serial, after arming ready==1, so an unheld
 * caller with ready==0 is a protocol violation and stops (fail closed). */
static inline int se_errno_crt_pick64(SeCpu*c,SeCrt*out,const SeErrnoCrt64*s){
 SeExecutionTurn*turn=c->execution_context;*out=*s->process;if(!turn||turn==s->main_turn)return 0;
 int index=-1;for(unsigned i=0;i<SE_THREAD_MAX;++i)if(&s->threads->slots[i].turn==turn){index=(int)i;break;}
 if(index<0||!turn->space)return c->error=SE_TARGET;
 if(!*s->ready){
  if(!turn->held)return c->error=SE_TARGET; /* lazy map needs the turn; post-arming ready==1 */
  if(se_heap_map(c,turn->space,s->page_base,s->cells_bytes,s->cells,0))return c->error;*s->ready=1;}
 out->base=s->page_base+64*(uint64_t)index-CRT_ERRNO;return 0;
}
/* Whole _errno route: armed-turn gate, cell selection, then the Win64 return
 * with the cell address in RAX. On the gate stop rip=target and the existing
 * error wins, exactly as the inline glue did. Turn-free capable (R21 par3 step 3):
 * with the page mapped at arming (se64_import_errno_arm64) the pick's ready path is
 * pure, so the gate accepts the parallel turn-free context exactly like the phase-5.2
 * wrapper guards; the lazy-map stop inside the pick still fails closed. */
static inline int se_errno_import64(SeCpu*c,const SeErrnoCrt64*s,int armed,uint64_t target){
 SeExecutionTurn*turn=c->execution_context;if(!armed||!turn||!(turn->held||se64_nt_turnfree_ctx64(c))){c->rip=target;return c->error=SE_TARGET;}
 SeCrt local;if(se_errno_crt_pick64(c,&local,s))return c->error;return se_crt_return(c,local.base+CRT_ERRNO);
}
#endif
