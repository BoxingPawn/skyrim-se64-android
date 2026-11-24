/* Native transport contract, not a guest IXAudio2/IClassFactory vtable.
 * Caller marshals validated guest bytes and selects actual observed COM ABI.
 * No guest pointers, callbacks, effects, codecs or donor HCOM32 are executed.
 * Transport is selected at runtime: a platform device when one opens (SDL on
 * HOST; AAudio via dlopen on Android, API 26+, no JVM dependency anywhere),
 * otherwise a null sink that accepts and discards frames so a device-less or
 * permission-less run (adb shell) keeps the XAudio2 graph alive. An explicitly
 * named device is never silently replaced by the fallback. */
#ifndef SE64_AUDIO_BACKEND64_H
#define SE64_AUDIO_BACKEND64_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SeAudioBackend64 SeAudioBackend64;
typedef uint64_t SeAudioEngine64;
enum{SE_AUDIO_OK=0,SE_AUDIO_ARGUMENT=1,SE_AUDIO_HANDLE=2,SE_AUDIO_BUSY=3,SE_AUDIO_NATIVE=4,SE_AUDIO_UNSUPPORTED=5,SE_AUDIO_LIMIT=6};
enum{SE_AUDIO_FLOAT32_LE=1};
typedef struct{uint32_t rate,channels,format,queue_limit_bytes;}SeAudioFormat64;
typedef struct{uint32_t references,device_open,running,queued_bytes,rate,channels,format,buffer_frames;}SeAudioState64;
SeAudioBackend64*se_audio_backend_new64(uint64_t token_base);
/* Refuse deletion while its one bounded engine is still referenced. */
int se_audio_backend_delete64(SeAudioBackend64*);
int se_audio_engine_create64(SeAudioBackend64*,SeAudioEngine64*out);
int se_audio_engine_addref64(SeAudioBackend64*,SeAudioEngine64,uint32_t*out);
int se_audio_engine_release64(SeAudioBackend64*,SeAudioEngine64,uint32_t*out);
/* count=-1 means enumeration is unavailable (including a manually forced
 * discard transport). Android otherwise exposes one logical default route.
 * SDL_AUDIODRIVER=se64-none is an explicit no-platform-audio profile: engine
 * creation snapshots it, count is zero, and open uses the discard sink without
 * SDL initialization, AAudio loading, a JVM or an audio thread. The XAudio2
 * provider exposes that profile as its named virtual null endpoint. */
int se_audio_device_count64(SeAudioBackend64*,SeAudioEngine64,int32_t*out);
int se_audio_device_name64(SeAudioBackend64*,SeAudioEngine64,uint32_t index,char*out,uint32_t capacity);
/* Transport actually serving an open engine sink: SE_AUDIO_SINK_NONE while
 * closed, SE_AUDIO_SINK_NULL when frames are accepted and discarded, or
 * SE_AUDIO_SINK_PLATFORM (SDL device on HOST, AAudio stream on Android). */
enum{SE_AUDIO_SINK_NONE=0,SE_AUDIO_SINK_NULL=1,SE_AUDIO_SINK_PLATFORM=2};
/* Opt-in: force the null sink so no real audio device/driver is touched (HOST
 * contracts; embedding diagnostics). Only while no sink is open. */
int se_audio_force_null_sink64(SeAudioBackend64*,int enable);
/* Report the transport selected at runtime for the given engine sink. */
int se_audio_sink_kind64(SeAudioBackend64*,SeAudioEngine64,int32_t*out);
int se_audio_open64(SeAudioBackend64*,SeAudioEngine64,const char*device_name,const SeAudioFormat64*);
int se_audio_start64(SeAudioBackend64*,SeAudioEngine64);
int se_audio_stop64(SeAudioBackend64*,SeAudioEngine64);
int se_audio_queue64(SeAudioBackend64*,SeAudioEngine64,const float*interleaved,uint32_t frames);
int se_audio_clear64(SeAudioBackend64*,SeAudioEngine64);
int se_audio_close64(SeAudioBackend64*,SeAudioEngine64);
int se_audio_state64(SeAudioBackend64*,SeAudioEngine64,SeAudioState64*out);
/* Opt-in callback endpoint only. UNSUPPORTED leaves the legacy contract intact.
 * Output is the opened device format; input_channels is 1/2/6, converted once
 * at the endpoint. Counters are cumulative for one engine lifetime. */
typedef struct {uint32_t rate,channels,channel_mask,callback_mode,device_buffer_frames;
 uint64_t underrun_frames,underruns,overruns,reconnects,callbacks;
 uint64_t stream_opens,stream_starts,queue_submissions,submitted_frames,xruns;
 int32_t xrun_count_available;} SeAudioEndpoint64;
int se_audio_endpoint64(SeAudioBackend64*,SeAudioEngine64,SeAudioEndpoint64*out);
#ifdef __cplusplus
}
#endif
#endif
