/* Driver glue for the merged XAudio2.7 native mixer (xaudio27_api.c).
 *
 * The embedder (pool-probe driver) routes IXAudio2 engine and voice thunks to
 * the typed proxy and calls these helpers around them, plus at wait/sleep safe
 * points where guest code may already run. The helpers own no guest state and
 * never execute guest code behind the embedder's back: guest callbacks are
 * entered only by the proxy's own pump (se_xaudio27_pump_callbacks64 ->
 * voice_callback -> se_call), i.e. the same guest-callback mechanism qsort64.h
 * (se_crt_callback) and the window dispatcher use.
 *
 * Declared profile:
 *  - the native mixer thread starts when the original's CreateMasteringVoice
 *    (engine thunk slot 10) returns S_OK; guest PCM queued so far is snapshotted
 *    on that guest turn and the thread never reads guest memory afterwards;
 *  - the guest thread that created the mastering voice owns callback delivery:
 *    safe points reached on any other turn (or without a held turn) defer, the
 *    bounded event ring keeps FIFO order across deferrals;
 *  - destroying the mastering voice stops the mixer first (mix_pass must never
 *    observe a dead master), then drains the remaining queued events once;
 *  - every failure the proxy reports is an explicit stop (SE_TARGET); success is
 *    never invented. Safe points with an empty queue change no guest state. */
#ifndef SE64_XAUDIO_GLUE64_H
#define SE64_XAUDIO_GLUE64_H
#include "runtime.h"
#include "abi.h"
#include "execution.h"
#include "xaudio27_api.h"
typedef struct{SeXAudio27*proxy;uint64_t owner,master;int started,pumping;uint32_t period_frames;const char*capture;uint32_t deferred,drained;uint64_t(*identity)(void*);}SeXAudioGlue64;
static inline uint64_t se_xaudio_glue_thread64(SeCpu*c){
 if(!c||!c->gs_base)return 0;
 SeCpu peek=*c;peek.error=0;uint64_t tid=se_load(&peek,c->gs_base+0x48,8);
 return peek.error?0:tid;}
static inline void se_xaudio_glue_arm64(SeXAudioGlue64*g,SeXAudio27*proxy,uint32_t period_frames,const char*capture){
 if(!g)return;g->proxy=proxy;g->owner=0;g->master=0;g->started=0;g->pumping=0;
 g->period_frames=period_frames;g->capture=capture;g->deferred=0;g->drained=0;g->identity=NULL;}
/* An embedder may supply its declared main/child identity provider when the
 * captured main TEB has no ClientId. Query a CPU copy: refusal cannot alter
 * the interrupted guest. No TEB field or guest register is repaired. */
/* Owner probes need a complete CPU copy only on this provider path. Keep
 * that storage out of the caller even under the production O2 compiler. */
static __attribute__((noinline)) uint64_t se_xaudio_glue_owner64(SeCpu*c,SeXAudioGlue64*g){
 if(!c)return 0;if(!g||!g->identity)return se_xaudio_glue_thread64(c);
 SeCpu peek=*c;peek.error=0;uint64_t tid=g->identity(&peek);return peek.error?0:tid;}
/* Drain queued IXAudio2VoiceCallback events (OnVoiceProcessingPassStart /
 * PassEnd, OnBufferStart / BufferEnd, OnLoopEnd, OnStreamEnd, OnVoiceError)
 * through the proxy pump on the owning guest thread's held turn. */
static inline int se_xaudio_glue_safe_point64(SeCpu*c,SeXAudioGlue64*g){
 if(!g)return SE_TARGET;
 if(c->error)return c->error;
 if(g->pumping)return SE_OK;
 if(!g->proxy)return SE_TARGET; /* armed but dead proxy: never fake delivery */
 SeExecutionTurn*turn=c->execution_context;
 if(!turn||!turn->held){g->deferred++;return SE_OK;} /* not a guest turn now */
 if(g->owner&&se_xaudio_glue_owner64(c,g)!=g->owner){g->deferred++;return SE_OK;}
 uint32_t pending=0;
 if(se_xaudio27_pending_callbacks64(g->proxy,&pending))return c->error=SE_TARGET;
 if(!pending)return SE_OK;
 g->pumping=1;int rc=se_xaudio27_pump_callbacks64(c,g->proxy);g->pumping=0;
 if(rc)return rc; /* guest handler stop propagates unchanged */
 g->drained+=pending;return SE_OK;}
static inline int se_xaudio_glue_stop64(SeCpu*c,SeXAudioGlue64*g){
 if(!g)return SE_TARGET;
 if(c->error)return c->error;
 if(!g->proxy)return SE_TARGET;
 if(g->started){int rc=se_xaudio27_mixer_stop64(g->proxy);g->started=0;if(rc)return c->error=SE_TARGET;}
 return se_xaudio_glue_safe_point64(c,g);} /* final drain keeps FIFO tail */
static inline int se_xaudio_glue_after_engine64(SeCpu*c,SeXAudioGlue64*g,int rc,uint64_t thunk){
 if(!g)return SE_TARGET;
 if(rc)return rc; /* failed import: unchanged stop semantics */
 if(c->error)return c->error;
 if(thunk==SE_XAUDIO27_THUNK+10*16&&!c->r[0]){ /* CreateMasteringVoice S_OK */
  if(g->started)return c->error=SE_TARGET; /* one mastering voice per profile */
  uint64_t out=se_winarg(c,1);if(c->error)return c->error;
  uint64_t master=out?se_load(c,out,8):0;if(c->error)return c->error;
  if(!master)return c->error=SE_TARGET;
  int start=se_xaudio27_mixer_start64(c,g->proxy,g->period_frames,g->capture);
  if(start)return c->error=SE_TARGET; /* PCM caps/native failure: explicit stop */
  g->master=master;g->owner=se_xaudio_glue_owner64(c,g);g->started=1;}
 return se_xaudio_glue_safe_point64(c,g);}
static inline int se_xaudio_glue_after_voice64(SeCpu*c,SeXAudioGlue64*g,int rc,uint64_t thunk){
 if(!g)return SE_TARGET;
 if(rc)return rc;
 if(c->error)return c->error;
 if(thunk==SE_XAUDIO27_VOICE_THUNK+18*16&&!c->r[0]&&g->started){ /* DestroyVoice */
  uint64_t object=se_winarg(c,0);if(c->error)return c->error;
  if(object==g->master)return se_xaudio_glue_stop64(c,g);}
 return se_xaudio_glue_safe_point64(c,g);}
#endif
