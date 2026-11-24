/* Opt-in (SE64_LANE_IMPORTS=1, all-v2) lane for the MAIN thread's PeekMessageA
 * in the declared headless profile. The original main loop polls PeekMessageA
 * hundreds of millions of times; as an exclusive import every call stops all
 * lanes twice. When the call provably has no effect other than returning FALSE
 * (queue has no pending WM_PAINT, no focus transition to deliver) it runs here
 * as an epoch reader: the DirectInput pump (its own gate; it drains SDL events
 * only on the SDL owner thread, which is the main thread), the focus snapshot
 * (atomics) and the unchanged se_peek_message_main_import. Anything else
 * (paint pending, focus change needing guest WndProc delivery, real SDL input,
 * errors) returns SE_CS_LANE_FALLBACK; the exclusive implementation then
 * repeats the (idempotent) pump and does the real work. */
#ifndef SE64_LANE_PEEK64_H
#define SE64_LANE_PEEK64_H
#include "execution.h"
#include "message_queue64.h"
typedef struct{
 SeMessageQueue64*queue;int*delivering;int*active;int*phase;void*input;
 int(*pump)(void*);int(*focus)(int*);
 int(*pending_input)(int*);int(*cursor)(int*,int*);int(*tick)(void*,uint64_t*);void*tick_context;
 const SeExecutionTurn*main_turn;
}SeLanePeek64;
static inline int se_lane_peek_message64(SeCpu*c,SeExecutionTurn*t,const SeLanePeek64*p){
 if(!se_execution_lane_pure_ok64(c,t)||t!=p->main_turn||!p->queue->hwnd||p->queue->paint_pending)return SE_CS_LANE_FALLBACK;
 if(!se_ptr(c,c->r[4],8,0)){c->error=0;return SE_CS_LANE_FALLBACK;}
 if(!(*p->delivering||!p->input||*p->phase!=2)){
  if(p->pump(p->input)<0)return SE_CS_LANE_FALLBACK;
  int focus=0,transport=p->focus(&focus);
  if(transport<0)return SE_CS_LANE_FALLBACK;
  if(transport){
   if(*p->active<0)*p->active=focus; /* the exclusive path records the first observation the same way */
   else if(*p->active!=focus)return SE_CS_LANE_FALLBACK; /* WndProc activation delivery needs the exclusive turn */
  }
 }
 p->queue->pending_input=p->pending_input;p->queue->cursor=p->cursor;p->queue->tick=p->tick;p->queue->tick_context=p->tick_context;
 uint64_t steps=c->steps;int rc=se_peek_message_main_import(c,p->queue);
 if(rc||c->error){c->steps=steps;c->error=0;return SE_CS_LANE_FALLBACK;}
 return rc;
}
#endif
