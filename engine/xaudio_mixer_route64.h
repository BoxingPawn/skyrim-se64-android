/* Connect typed XAudio calls to the already implemented native mixer.
 * A source Start/Submit call alone never advances SamplesPlayed. The runtime
 * must start a processing thread after successful CreateMasteringVoice and
 * join it BEFORE DestroyVoice closes that mastering voice's native endpoint.
 *
 * Legacy xaudio_glue64.h queued-callback profile: callbacks are pumped
 * on held turns of the mastering-voice creator, never on a borrowed CPU or the
 * native mixer thread. This is not a Windows callback-thread identity oracle.
 * Dedicated mode uses existing child allocation/identity and synchronous
 * callbacks on that child's turns; sink output and joins release the turn.
 * Allocation/native startup failures are fatal lifecycle stops after the real
 * successful creation, not fabricated HRESULTs or a rolled-back creation.
 */
#ifndef SE64_XAUDIO_MIXER_ROUTE64_H
#define SE64_XAUDIO_MIXER_ROUTE64_H
#include "xaudio_glue64.h"
#include "guest_threads.h"
#define SE_XAUDIO_WORKER64 UINT64_C(0x7014000000)
typedef struct {
 SeXAudioGlue64 glue;
 uint64_t master_vtable;
 unsigned dispatch_poll;
 SeGuestThreads*threads;uint64_t worker_handle;SeCpu*worker_cpu;
 int dedicated,worker_status,joining;
} SeXAudioMixerRoute64;
static inline void se_xaudio_mixer_route_setup64(SeXAudioMixerRoute64*s,
 SeXAudio27*p,uint32_t frames,const char*capture,uint64_t(*identity)(void*)){
 memset(s,0,sizeof(*s));se_xaudio_glue_arm64(&s->glue,p,frames,capture);s->glue.identity=identity;
}
/* R21 audiotf1 'a' (se64.nt "2a"): live registration for the driver's audio
 * switch hook. The FIRST started dedicated route of the process is the live
 * one (one native XAudio2 engine on the device); it is dropped when stopped.
 * With no live route the switch is a logged no-op. */
static SeXAudioMixerRoute64*se_xaudio_live_route64; /* R21 audiotf1: written under the guest turn by the starter, read by the NT poll thread with no shared lock -> atomic both sides */
static void se_xaudio_mixer_turnfree_apply64(int on){
 SeXAudioMixerRoute64*s=__atomic_load_n(&se_xaudio_live_route64,__ATOMIC_ACQUIRE);
 if(!s){ /* R21 audiotf2: NT arming runs before any XAudio engine exists. That
  * apply is a benign no-op (the switch stays armed; the poll re-applies it
  * once a route is live) - say so instead of an error-looking rc. Never a stop. */
  fprintf(stderr,"xaudio27_turnfree_apply on=%d live=0 noop=1\n",on);return;}
 int rc=se_xaudio27_mixer_set_turnfree64(s->glue.proxy,on);
 fprintf(stderr,"xaudio27_turnfree_apply on=%d live=1 rc=%d\n",on,rc);
}
/* Called once by the embedding before mastering creation. The legacy mode is
 * explicit; an unknown value stops initialization rather than silently using
 * a different callback identity. All route state is protected by guest turns. */
static inline int se_xaudio_mixer_thread_setup64(SeXAudioMixerRoute64*s,SeGuestThreads*p,const char*mode){
 if(!s||!p||s->glue.started)return SE_TARGET;
 if(mode&&strcmp(mode,"thread")&&strcmp(mode,"creator"))return SE_TARGET;
 s->threads=p;s->dedicated=!mode||!strcmp(mode,"thread");return SE_OK;
}
static inline int se_xaudio_worker_enter64(void*raw,SeCpu**out){
 SeXAudioMixerRoute64*s=raw;SeCpu*c=s->worker_cpu;
 if(!c||c->error)return SE_TARGET;
 SeExecutionTurn*t=c->execution_context;
 if(!t||t->held||se_execution_enter(t))return SE_TARGET;
 se_execution_refresh(c,t);*out=c;return SE_OK;
}
static inline int se_xaudio_worker_leave64(void*raw,SeCpu*c){
 SeXAudioMixerRoute64*s=raw;if(!c||c!=s->worker_cpu)return SE_TARGET;
 SeExecutionTurn*t=c->execution_context;
 return !t||!t->held?SE_TARGET:se_execution_leave(t);
}
/* Called by the native provider only around isolated original-reverb DSP or
 * while a guest import waits for audio_lock. Validate this process binding;
 * no borrowed CPUs or changed guest state. Resume refreshes shared VM views. */
static _Thread_local SeCpu*se_xaudio_suspended_cpu64;
static inline int se_xaudio_native_suspend64(void*raw,SeCpu*c){
 SeXAudioMixerRoute64*s=raw;SeExecutionTurn*t=c?c->execution_context:NULL;
 if(!s||!s->threads||!t||!t->process||!t->held||(t->parallel&&(!se_execution_parallel_all64(t)||!t->import_depth))||t->epoch_active||t->process!=s->threads->execution||se_xaudio_suspended_cpu64||
    !pthread_equal(__atomic_load_n(&t->process->owner,__ATOMIC_RELAXED),pthread_self()))return SE_TARGET;
 int rc=se_execution_leave(t);if(!rc)se_xaudio_suspended_cpu64=c;return rc;
}
static inline int se_xaudio_native_resume64(void*raw,SeCpu*c){
 SeXAudioMixerRoute64*s=raw;SeExecutionTurn*t=c?c->execution_context:NULL;
 if(!s||!s->threads||!t||!t->process||t->held||(t->parallel&&(!se_execution_parallel_all64(t)||!t->import_depth))||t->epoch_active||t->process!=s->threads->execution||se_xaudio_suspended_cpu64!=c||se_execution_enter(t))return SE_TARGET;
 se_execution_refresh(c,t);se_xaudio_suspended_cpu64=NULL;return SE_OK;
}
/* This is a host-provider entry, never an original game instruction/branch.
 * SeGuestThreads has already allocated stack+TEB/static TLS and run the same
 * embedder's per-child CRT/identity initialization as every other child. */
static inline int se_xaudio_mixer_worker64(SeCpu*c,SeXAudioMixerRoute64*s){
 SeExecutionTurn*t=c->execution_context;
 if(!s||!s->dedicated||!s->worker_handle||!s->threads||s->worker_cpu||
    !t||!t->held||t->parallel||t->process!=s->threads->execution)return c->error=SE_TARGET;
 s->worker_cpu=c;
 if(se_execution_leave(t))return c->error=SE_TARGET;
 int rc=se_xaudio27_mixer_run_current64(s->glue.proxy);
 if(se_execution_enter(t))return c->error=SE_TARGET;
 se_execution_refresh(c,t);
 /* A native sink/allocation failure is reported by the provider's genuine
  * OnCriticalError/HRESULT path. A guest callback/ownership fault stays an
  * explicit CPU stop, retaining that worker's exact diagnostic state. */
 s->worker_status=c->error?c->error:(rc&&rc!=SE_AUDIO_NATIVE)?SE_TARGET:SE_OK;
 if(s->worker_status)return c->error=s->worker_status;
 /* Consume only our host-owned thread entry frame, using ordinary ABI RET. */
 return se_crt_return(c,0);
}
static inline int se_xaudio_mixer_thread_start64(SeCpu*c,SeXAudioMixerRoute64*s){
 SeXAudioGlue64*g=&s->glue;SeExecutionTurn*t=c->execution_context;
 if(!s->threads||!t||!t->held||s->worker_handle||s->joining){se_xaudio27_log_rejection64(c,g->proxy,SE_XAUDIO27_THUNK+160,!s->threads?"master_worker_missing_registry":!t?"master_worker_missing_turn":!t->held?"master_worker_unheld_turn":s->worker_handle?"master_worker_already_created":"master_worker_joining");return c->error=SE_TARGET;}
 uint64_t out=se_winarg(c,1),master=out?se_load(c,out,8):0;
 if(c->error){se_xaudio27_log_rejection64(c,g->proxy,SE_XAUDIO27_THUNK+160,"master_worker_output_memory");return c->error;}if(!master){se_xaudio27_log_rejection64(c,g->proxy,SE_XAUDIO27_THUNK+160,"master_worker_missing_master");return c->error=SE_TARGET;}
 SeXAudioMixerTurn64 native={s,se_xaudio_native_suspend64,se_xaudio_native_resume64};
 if(se_xaudio27_mixer_set_turn_hooks64(g->proxy,&native)){se_xaudio27_log_rejection64(c,g->proxy,SE_XAUDIO27_THUNK+160,"master_worker_turn_hooks");return c->error=SE_TARGET;}
 SeXAudioMixerGuest64 hooks={s,se_xaudio_worker_enter64,se_xaudio_worker_leave64};
 if(se_xaudio27_mixer_prepare_current64(c,g->proxy,g->period_frames,g->capture,&hooks)){se_xaudio27_log_rejection64(c,g->proxy,SE_XAUDIO27_THUNK+160,"master_worker_mixer_prepare");return c->error=SE_TARGET;}
 s->worker_cpu=NULL;s->worker_status=0;
 /* Default stack uses the existing private 512KiB committed slot and PE TLS
  * template. Thread handle/identity are real registry generations, not aliases
  * of the caller. Creation cannot run until this creator releases its turn. */
 s->worker_handle=se_guest_thread_create(c,t,s->threads,0,0,SE_XAUDIO_WORKER64,0,0,0);
 if(s->worker_handle&&!se_xaudio_live_route64)__atomic_store_n(&se_xaudio_live_route64,s,__ATOMIC_RELEASE); /* R21 audiotf1 'a' */
 if(!s->worker_handle){se_xaudio27_mixer_request_stop64(g->proxy);se_xaudio27_mixer_finish_current64(g->proxy);se_xaudio27_log_rejection64(c,g->proxy,SE_XAUDIO27_THUNK+160,"master_worker_thread_create");return c->error?c->error:(c->error=SE_TARGET);}
 g->master=master;g->owner=se_xaudio_glue_owner64(c,g);g->started=1;
 fprintf(stderr,"xaudio_processing_thread64 handle=0x%llx quantum=%u dedicated_guest_cpu=1\n",(unsigned long long)s->worker_handle,g->period_frames);
 return SE_OK;
}
static inline int se_xaudio_mixer_thread_stop64(SeCpu*c,SeXAudioMixerRoute64*s){
 SeExecutionTurn*t=c->execution_context;SeXAudioGlue64*g=&s->glue;
 if(c->error)return c->error;
 if(!t||!t->held||!s->worker_handle||s->joining||c==s->worker_cpu)return c->error=SE_TARGET;
 /* Mark first: another guest caller can run while we join. Reject its XAudio
  * graph mutation until the initiating destroy resumes on its own turn. */
 s->joining=1;
 if(se_xaudio27_mixer_request_stop64(g->proxy))return c->error=SE_TARGET;
 if(se_execution_leave(t))return c->error=SE_TARGET;
 SeCpu probe=*c;probe.error=0;
 uint32_t wait=se_thread_operation(&probe,&s->threads->native,SE_THREAD_WAIT,s->worker_handle,10000);
 int joined=0;
 if(!wait){pthread_mutex_lock(&s->threads->native.gate);
  SeThread*thread=se_thread_locked(&s->threads->native,s->worker_handle);
  joined=thread&&thread->finished&&!se_thread_join_locked(thread);
  pthread_mutex_unlock(&s->threads->native.gate);}
 if(se_execution_enter(t))return c->error=SE_TARGET;
 se_execution_refresh(c,t);
 if(wait||!joined||probe.error||s->worker_status)return c->error=SE_TARGET;
 if(se_xaudio27_mixer_finish_current64(g->proxy))return c->error=SE_TARGET;
 probe=*c;if(!se_thread_operation(&probe,&s->threads->native,SE_THREAD_CLOSE,s->worker_handle,0)||probe.error)return c->error=SE_TARGET;
 s->worker_handle=0;s->worker_cpu=NULL;g->started=0;s->joining=0;
 if(se_xaudio_live_route64==s)__atomic_store_n(&se_xaudio_live_route64,NULL,__ATOMIC_RELEASE); /* R21 audiotf1 'a' */
 return SE_OK;
}
/* Lifecycle/graph changes from other threads must wait for the processing
 * callback to return. Queries, buffer streaming and ordinary parameter setters
 * stay callable while a handler waits on a guest CS. Same-callback lifecycle
 * calls reach the provider's existing explicit refusal, never self-wait. */
#ifndef SE_XAUDIO_ROUTE_RETRY_LIMIT64
#define SE_XAUDIO_ROUTE_RETRY_LIMIT64 100000u
#endif
#ifndef SE_XAUDIO_ROUTE_RETRY_HOOK64
#define SE_XAUDIO_ROUTE_RETRY_HOOK64(c,s,attempt) ((void)0)
#endif
static inline int se_xaudio_mixer_graph_wait64(SeCpu*c,SeXAudioMixerRoute64*s,uint64_t target){
 if(!s->dedicated||!s->glue.started)return SE_OK;
 int graph=0;
 if(target>=SE_XAUDIO27_THUNK&&target<SE_XAUDIO27_THUNK+32*16){
  unsigned slot=(unsigned)((target-SE_XAUDIO27_THUNK)/16);
  graph=slot==2||(slot>=6&&slot<=12);
 }else if(target>=SE_XAUDIO27_VOICE_THUNK&&target<SE_XAUDIO27_VOICE_THUNK+32*16){
  unsigned slot=(unsigned)((target-SE_XAUDIO27_VOICE_THUNK)/16);
  graph=slot==1||slot==2||slot==18||slot==28;
 }
 if(!graph)return SE_OK;
 SeExecutionTurn*t=c->execution_context;uint64_t begin=se_turn_now_ns();int reported=0;
 while(se_xaudio27_foreign_callback64(s->glue.proxy)){
  /* A slow callback/DSP pass is not a Windows API failure. The enclosing
   * run watchdog owns cancellation. Keep yielding the caller's turn until
   * the real processing activity retires, without changing its arguments. */
  if(!reported&&se_turn_now_ns()-begin>UINT64_C(10000000000)){
   fprintf(stderr,"xaudio27_graph_wait64 event=slow target=0x%llx elapsed_ns=%llu\n",(unsigned long long)target,(unsigned long long)(se_turn_now_ns()-begin));reported=1;
  }
  if(se_execution_leave(t)){se_xaudio27_log_rejection64(c,s->glue.proxy,target,"graph_wait_leave_turn");return c->error=SE_TARGET;}
  struct timespec nap={0,1000000};nanosleep(&nap,NULL);
  if(se_execution_enter(t)){se_xaudio27_log_rejection64(c,s->glue.proxy,target,"graph_wait_enter_turn");return c->error=SE_TARGET;}se_execution_refresh(c,t);
  if(s->joining||s->worker_status){se_xaudio27_log_rejection64(c,s->glue.proxy,target,s->joining?"graph_wait_join_in_progress":"graph_wait_worker_failed");return c->error=SE_TARGET;}
 }
 if(reported)fprintf(stderr,"xaudio27_graph_wait64 event=complete target=0x%llx elapsed_ns=%llu\n",(unsigned long long)target,(unsigned long long)(se_turn_now_ns()-begin));
 return SE_OK;
}
static inline int se_xaudio_mixer_route64(SeCpu*c,SeXAudioMixerRoute64*s,uint64_t target){
 if(c->error)return c->error;
 SeExecutionTurn*t=c->execution_context;
 if(!s||!s->glue.proxy||!t||!t->held||!se_xaudio27_is_thunk64(target)){se_xaudio27_log_rejection64(c,s?s->glue.proxy:NULL,target,!s?"missing_route":!s->glue.proxy?"missing_proxy":!t?"missing_execution_turn":!t->held?"unheld_execution_turn":"unknown_thunk");return c->error=SE_TARGET;}
 SeXAudioGlue64*g=&s->glue;
 if(s->joining||s->worker_status){se_xaudio27_log_rejection64(c,s->glue.proxy,target,s->joining?"join_in_progress":"worker_failed");return c->error=SE_TARGET;}
 if(se_xaudio_mixer_graph_wait64(c,s,target))return c->error;
 if(target==SE_XAUDIO27_THUNK+10*16&&!se_xaudio_glue_owner64(c,g)){se_xaudio27_log_rejection64(c,g->proxy,target,"master_owner_identity");return c->error=SE_TARGET;}
 int destroy_master=target==SE_XAUDIO27_VOICE_THUNK+18*16&&g->started&&c->r[1]==g->master;
 if(target==SE_XAUDIO27_THUNK+2*16){
  int final=0;if(se_xaudio27_release_preflight64(c,g->proxy,&final))return c->error;
  if(final&&g->started){
   if(s->dedicated?se_xaudio_mixer_thread_stop64(c,s):se_xaudio_glue_stop64(c,g))return c->error;
  }
 }
 if(destroy_master){
  /* Reject corrupted object/return memory before stopping a running graph.
   * The provider validates the same live mastering object and vtable next. */
  if(!se_ptr(c,c->r[4],8,0))return c->error;
  uint64_t table=se_load(c,g->master,8);if(c->error)return c->error;
  if(table!=s->master_vtable)return c->error=SE_TARGET;
  int ready=se_xaudio27_destroy_preflight64(c,g->proxy);
  if(c->error)return c->error;
  if(ready!=SE_OK&&ready!=SE_XAUDIO27_DESTROY_BLOCKED)return c->error=SE_TARGET;
  if(ready==SE_OK&&(s->dedicated?se_xaudio_mixer_thread_stop64(c,s):se_xaudio_glue_stop64(c,g)))return c->error;
 }
 (void)se_xaudio27_take_foreign_retry64(g->proxy); /* drop a flag left by a refusal outside this route */
 int rc=se_xaudio27_route64(c,g->proxy,target);
 /* Lifecycle call refused ONLY because another native thread entered a processing pass after the graph wait saw an idle mixer: the refusal changed
  * no state, so wait again (turn released) and retry instead of stopping the whole game (parturn6; unbounded like a real XAudio2 blocking wait). */
 for(unsigned attempt=0;rc&&se_xaudio27_take_foreign_retry64(g->proxy);++attempt){
  if(attempt>=SE_XAUDIO_ROUTE_RETRY_LIMIT64){se_xaudio27_log_rejection64(c,g->proxy,target,"foreign_callback_retry_exhausted");return rc;}
  c->error=0;
  SE_XAUDIO_ROUTE_RETRY_HOOK64(c,s,attempt);
  if(se_xaudio_mixer_graph_wait64(c,s,target))return c->error;
  SeExecutionTurn*rt=c->execution_context;
  if(se_execution_leave(rt)){se_xaudio27_log_rejection64(c,g->proxy,target,"retry_leave_turn");return c->error=SE_TARGET;}
  struct timespec nap={0,200000};nanosleep(&nap,NULL);
  if(se_execution_enter(rt)){se_xaudio27_log_rejection64(c,g->proxy,target,"retry_enter_turn");return c->error=SE_TARGET;}se_execution_refresh(c,rt);
  rc=se_xaudio27_route64(c,g->proxy,target);
 }
 if(rc)return rc;
 if(target>=SE_XAUDIO27_THUNK&&target<SE_XAUDIO27_THUNK+16*SE_XAUDIO27_THUNK_SLOTS){
  if(s->dedicated){
   if(target==SE_XAUDIO27_THUNK+10*16&&!c->r[0]&&se_xaudio_mixer_thread_start64(c,s))return c->error;
  }else if(se_xaudio_glue_after_engine64(c,g,rc,target))return c->error;
  if(target==SE_XAUDIO27_THUNK+10*16&&!c->r[0]){
   s->master_vtable=se_load(c,g->master,8);if(c->error)return c->error;
  }
  return SE_OK;
 }
 return s->dedicated?SE_OK:se_xaudio_glue_safe_point64(c,g);
}
/* The creator may leave XAudio entirely after initialization. Continue queued
 * delivery at its ordinary held dispatch turns; other guest threads defer.
 * Polling every 128 creator dispatches bounds the queue-check overhead. */
static inline int se_xaudio_mixer_dispatch64(SeCpu*c,SeXAudioMixerRoute64*s){
 if(c->error)return c->error;
 SeExecutionTurn*t=c->execution_context;
 if(!t||!t->held)return SE_OK; /* parallel guest bodies do not own shared route state */
 if(!s)return SE_OK;
 if(s->worker_status)return c->error=SE_TARGET;
 if(s->dedicated||!s->glue.started||s->glue.pumping)return SE_OK;
 if(se_xaudio_glue_owner64(c,&s->glue)!=s->glue.owner)return SE_OK;
 if(++s->dispatch_poll<128)return SE_OK;s->dispatch_poll=0;
 return se_xaudio_glue_safe_point64(c,&s->glue);
}
#endif
