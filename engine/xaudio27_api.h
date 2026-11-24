#ifndef SE64_XAUDIO27_API_H
#define SE64_XAUDIO27_API_H
#include "runtime.h"
#include "com64.h"
#include "native_audio64.h"
typedef struct SeXAudio27 SeXAudio27;
#define SE_XAUDIO27_THUNK UINT64_C(0x7009000000)
#define SE_XAUDIO27_VOICE_THUNK UINT64_C(0x7009001000)
/* All published vtable entries have a route, including reserved slots that
 * the typed provider rejects explicitly. Misaligned targets in these ranges
 * reach the provider's validation rather than another import family. */
#define SE_XAUDIO27_THUNK_SLOTS 32u
static inline int se_xaudio27_is_thunk64(uint64_t target){
 return (target>=SE_XAUDIO27_THUNK&&target<SE_XAUDIO27_THUNK+16*SE_XAUDIO27_THUNK_SLOTS)||
        (target>=SE_XAUDIO27_VOICE_THUNK&&target<SE_XAUDIO27_VOICE_THUNK+16*SE_XAUDIO27_THUNK_SLOTS);
}
/* The IXAudio2 vtable models the DirectX SDK XAudio2 2.7 ABI. Its mastering
 * input accepts 0/default or 1..64 channels and 0/default or 1,000..200,000
 * Hz in 100-Hz quanta. The native endpoint is reported/opened as stereo
 * float32 at 48 kHz for legacy transports. Opt-in AAudio reports its opened
 * mono/stereo/back-5.1 endpoint and accepts those mastering layouts; see
 * android-aaudio-output64.md. Legacy layouts through 7.1 use the default speaker
 * mapping, including 5.1-to-stereo fold-down. A declared virtual null
 * endpoint accepts the same valid inputs and discards its output. */
/* Caller owns backend and mapped64KiB guest proxy range; neither is freed here.
 * 768 simultaneous voice proxies share one method table, disjoint from XAPO
 * objects/tables. Exhaustion is an explicit provider stop, not a retail limit.
 * Guest callbacks are only entered by se_xaudio27_render_turn64 while the
 * embedder owns a guest execution turn for its audio worker. */
SeXAudio27*se_xaudio27_new(uint64_t,SeAudioBackend64*);
int se_xaudio27_delete(SeXAudio27*);
int se_xaudio27_cocreate(SeCpu*,SeXAudio27*,SeComThread*,uint64_t logical_thread);
/* Source creation preserves the retail 2.7 DWORD creation flags, including
 * MUSIC (0x10), in GetVoiceDetails. MUSIC/other inert bits do not start a
 * voice or alter PCM processing. NOPITCH/NOSRC creation is accepted (NOSRC implies NOPITCH); NOSRC
 * requires matching route rates, and changing NOPITCH pitch stops explicitly.
 * USEFILTER uses the retail four-mode state-variable filter; sends also
 * accept SEND_USEFILTER (0x80). */
int se_xaudio27_dispatch(SeCpu*,SeXAudio27*,uint64_t);
/* Set/GetOutputMatrix use documented destination rows: D*SourceChannels+S.
 * Set accepts read-only coefficient memory; invalid coefficient lists leave
 * the previously installed route intact. NULL selects a sole destination.
 * Deferred setters use bounded owned copies (1024 operations); CommitChanges
 * selects an ID or commits all (0). StopEngine commits all; while stopped,
 * setters apply immediately. Gain/matrix getters expose requested state,
 * frequency/effect/filter getters expose active state. See xaudio27-surface64.md. */
int se_xaudio27_voice_dispatch(SeCpu*,SeXAudio27*,uint64_t);
/* R21 audiotf2 'v': turn-free SetVolume/SetOutputMatrix/GetState under audio_lock only;
 * 1 = served, 0 = declined (CPU/provider unchanged, run the turn-bound path). */
int se_xaudio27_voice_tf64(SeCpu*,SeXAudio27*,uint64_t,int turn_held);
/* Preflight before joining a mastering mixer. Inbound sends make the void
 * DestroyVoice return normally without changing the graph. BLOCKED is an
 * internal result (CPU.error remains zero), never a guest HRESULT. Invalid
 * object/return/callback states retain the declared explicit-stop behavior. */
#define SE_XAUDIO27_DESTROY_BLOCKED 1
int se_xaudio27_destroy_preflight64(SeCpu*,SeXAudio27*);
/* Validate Release and report whether the actual reference is final. A final
 * release joins the mixer, then destroys all still-owned voices/effect refs. */
int se_xaudio27_release_preflight64(SeCpu*,SeXAudio27*,int*final);
/* 1 while a callback on another native guest thread keeps the graph live;
 * 0 for idle or the caller's own callback scope. NULL returns 1 (busy).
 * Query only a live proxy; it does not enter or execute any callback. */
int se_xaudio27_foreign_callback64(SeXAudio27*);
int se_xaudio27_take_foreign_retry64(SeXAudio27*); /* 1 once after a lifecycle call was refused only because ANOTHER thread was inside a processing callback */
/* Failure-only diagnostic; never changes guest CPU/memory. Also callable by
 * embedding guards before provider dispatch. Graph snapshot uses trylock and
 * explicitly reports when another processing pass owns it. */
void se_xaudio27_log_rejection64(SeCpu*,SeXAudio27*,uint64_t,const char*);
static inline int se_xaudio27_route64(SeCpu*c,SeXAudio27*p,uint64_t target){
 if(c->error)return c->error;
 if(target>=SE_XAUDIO27_VOICE_THUNK&&target<SE_XAUDIO27_VOICE_THUNK+16*SE_XAUDIO27_THUNK_SLOTS)
  return se_xaudio27_voice_dispatch(c,p,target);
 if(target>=SE_XAUDIO27_THUNK&&target<SE_XAUDIO27_THUNK+16*SE_XAUDIO27_THUNK_SLOTS)
  return se_xaudio27_dispatch(c,p,target);
 return c->error=SE_TARGET;
}
/* Run one deterministic audio processing pass on a guest audio-thread turn.
 * The caller supplies the output buffer; the mixer reads guest source memory
 * only as frames are consumed, before issuing OnBufferEnd. The opted-in
 * callback AAudio profile requires the native mixer and stops this stereo API. */
int se_xaudio27_render_turn64(SeCpu*,SeXAudio27*,float*stereo,uint32_t frames);
/* On a backend that truthfully enumerates zero physical outputs, IXAudio2
 * exposes one named logical "SE64_Null_Sink" endpoint. It is backed by the
 * native discard transport, so the original BSAudio factory can initialize
 * without claiming that a speaker exists. An unknown device-count result
 * remains an explicit stop. */
/* Optional raw interleaved float32 sink for headless runs/contracts. Path is
 * host-owned and never derived from a guest string. NULL disables recording. */
int se_xaudio27_set_null_sink64(SeXAudio27*,const char*path);
/* Native mixer thread: mixes the guest graph off the guest CPU and pushes
 * stereo float frames to the SDL device opened at CreateMasteringVoice.
 * Guest PCM still queued at start is snapshotted on the caller's guest turn;
 * buffers submitted afterwards are copied at SubmitSourceBuffer. While the
 * thread runs, render_turn64 stops (SE_TARGET) and API state is serialized
 * through an internal lock. wav_capture (host path, never guest-derived, may
 * be NULL) records the mixed output as f32le WAV for verification. */
int se_xaudio27_mixer_start64(SeCpu*,SeXAudio27*,uint32_t period_frames,const char*wav_capture);
/* Optional mixer-thread guest execution. enter must supply a dedicated CPU,
 * stack and TEB/TLS on this native thread while holding its guest turn. leave
 * releases that turn. Neither hook runs with audio_lock held. Guest callbacks
 * run inline between these hooks; the ordinary start64 path keeps queued
 * delivery for embedders that have no audio-thread guest context. */
typedef struct {
 void*context;
 int(*enter)(void*,SeCpu**);
 int(*leave)(void*,SeCpu*);
} SeXAudioMixerGuest64;
/* Optional embedding turn bridge for isolated native DSP. Separate from the
 * existing guest-hook ABI: old embedders remain valid and retain old policy.
 * Suspend/resume apply to ANY caller CPU bound to this process, including
 * imports waiting for the audio mutex, not only the processing CPU. */
typedef struct{void*context;int(*suspend)(void*,SeCpu*);int(*resume)(void*,SeCpu*);}SeXAudioMixerTurn64;
int se_xaudio27_mixer_set_turn_hooks64(SeXAudio27*,const SeXAudioMixerTurn64*);
/* R21 audiotf1 'a' (se64.nt "2a"): native mix passes run under audio_lock
 * only; guest seams borrow the worker turn for exactly the guest invocation.
 * Default (flag off) is byte-identical. Needs the native mixer + the route's
 * turn hooks (alock's suspend-before-audio_lock-wait law). */
int se_xaudio27_mixer_set_turnfree64(SeXAudio27*,int);
int se_xaudio27_mixer_start_guest64(SeCpu*,SeXAudio27*,uint32_t,const char*,const SeXAudioMixerGuest64*);
/* Managed worker variant: prepare on creator turn, run on an existing native
 * guest thread, request cancellation before releasing the joining turn, and
 * finish only after that managed thread has been joined. No second pthread. */
int se_xaudio27_mixer_prepare_current64(SeCpu*,SeXAudio27*,uint32_t,const char*,const SeXAudioMixerGuest64*);
int se_xaudio27_mixer_run_current64(SeXAudio27*);
int se_xaudio27_mixer_request_stop64(SeXAudio27*);
int se_xaudio27_mixer_finish_current64(SeXAudio27*);
int se_xaudio27_mixer_stop64(SeXAudio27*);
/* Weak-overridable mixer output-buffer allocator (default: malloc). Contracts
 * override it to inject allocation failure: the mixer thread then records the
 * failure in mixer_stats64 errors and self-stops; it stays joinable, so
 * se_xaudio27_mixer_stop64 joins it and finalizes the capture instead of
 * returning BUSY. */
void*se_xaudio27_mix_buffer_alloc64(size_t bytes);
/* Deliver queued guest voice callbacks (native mixer mode). Must be called on
 * a guest execution turn: the guest handlers run here, never on the mixer
 * thread. Ordering per voice: OnVoiceProcessingPassStart, per buffer
 * OnBufferStart / OnLoopEnd / OnBufferEnd / OnStreamEnd, PassEnd. */
int se_xaudio27_pump_callbacks64(SeCpu*,SeXAudio27*);
int se_xaudio27_pending_callbacks64(SeXAudio27*,uint32_t*out);
/* Wait until every live source voice drained its queue, or timeout ms. The
 * caller keeps pumping callbacks meanwhile. 0 idle, SE_AUDIO_BUSY timeout. */
int se_xaudio27_mixer_wait_idle64(SeXAudio27*,uint32_t timeout_ms);
/* Native mixer diagnostics: skipped passes (event ring tight / errors),
 * internal errors, frames accepted by the SDL transport, frames captured. */
int se_xaudio27_mixer_stats64(SeXAudio27*,uint32_t*skips,uint32_t*errors,uint64_t*delivered_frames,uint64_t*captured_frames);
#endif
