#include "native_audio64.h"
#include "core_plan64.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdatomic.h>
#ifdef __ANDROID__
/* Native AAudio transport: no Java calls and no JVM attachment. In the APK
 * exec-child profile there is no JavaVM to attach. The explicit callback
 * opt-in fails if output cannot open; only the legacy path discards on loss.
 * Callback mode requires the API-32 channel-mask API; build target is 33. */
#include <aaudio/AAudio.h>
#include "app_lifecycle64.h"
#include <dlfcn.h>
#include <time.h>
#else
#include <SDL.h>
#endif
#ifdef __ANDROID__
typedef struct{int resolved,failed;void*lib;
 __typeof__(&AAudio_createStreamBuilder) create_builder;
 void(*set_rate)(AAudioStreamBuilder*,int32_t);
 void(*set_channels)(AAudioStreamBuilder*,int32_t);
 void(*set_format)(AAudioStreamBuilder*,aaudio_format_t);
 aaudio_result_t(*open)(AAudioStreamBuilder*,AAudioStream**);
 aaudio_result_t(*builder_delete)(AAudioStreamBuilder*);
 aaudio_result_t(*start)(AAudioStream*);
 aaudio_result_t(*pause)(AAudioStream*);
 aaudio_result_t(*stop)(AAudioStream*);
 aaudio_result_t(*flush)(AAudioStream*);
 aaudio_result_t(*close)(AAudioStream*);
 aaudio_result_t(*write)(AAudioStream*,const void*,int32_t,int64_t);
 int32_t(*get_rate)(AAudioStream*);
 int32_t(*get_channels)(AAudioStream*);
 aaudio_format_t(*get_format)(AAudioStream*);
 int32_t(*get_buffer_frames)(AAudioStream*);
 aaudio_stream_state_t(*get_state)(AAudioStream*);
 aaudio_result_t(*get_timestamp)(AAudioStream*,clockid_t,int64_t*,int64_t*);
 void(*set_performance)(AAudioStreamBuilder*,aaudio_performance_mode_t);
 void(*set_sharing)(AAudioStreamBuilder*,aaudio_sharing_mode_t);
 void(*set_direction)(AAudioStreamBuilder*,aaudio_direction_t);
 void(*set_data_callback)(AAudioStreamBuilder*,AAudioStream_dataCallback,void*);
 void(*set_error_callback)(AAudioStreamBuilder*,AAudioStream_errorCallback,void*);
 int32_t(*get_device)(AAudioStream*);
 aaudio_performance_mode_t(*get_performance)(AAudioStream*);
 aaudio_sharing_mode_t(*get_sharing)(AAudioStream*);
 int32_t(*get_xrun_count)(AAudioStream*);
 void(*set_mask)(AAudioStreamBuilder*,aaudio_channel_mask_t);
}SeAAudioApi;
#endif
struct SeAudioBackend64{pthread_mutex_t gate;uint64_t base,generation,token;uint32_t refs;
 int force_null,profile_null;int32_t sink;uint32_t running;SeAudioFormat64 format;
#ifndef __ANDROID__
 SDL_AudioDeviceID device;SDL_AudioSpec spec;int subsystem_owned;
#else
 AAudioStream*stream;uint64_t submitted,first_write_ns;
 SeAppLifecycleReader64 lifecycle;
 _Atomic int app_active;
 SeAAudioApi aa;
 /* Callback never takes gate/control, calls AAudio, allocates or logs. A
  * separate service thread owns every stream lifecycle operation. The mixer
  * is the sole producer, serialized by gate; the callback is sole consumer. */
 int callback_mode,null_output,ready,initial_ok;pthread_t service;
 pthread_mutex_t control;pthread_cond_t ready_cond;
 _Atomic int service_stop,want_running,healthy,callback_error;
 _Atomic uint32_t endpoint_buffer_frames;
 _Atomic uint64_t read_frame,write_frame,clear_epoch,underrun_frames,underruns,overruns,reconnects,callbacks;
 _Atomic uint64_t stream_opens,stream_starts,queue_submissions,xruns;
 _Atomic int32_t xrun_count_available;
 uint32_t endpoint_channels,endpoint_rate,ring_limit;
 uint32_t aa_rapid_disconnects;
 int aa_force_normal_perf;
 uint64_t aa_open_ns;
 float ring[8192*6];
#endif
};
static int valid(SeAudioBackend64*p,uint64_t h){return p->refs&&h==p->token;}
#ifdef __ANDROID__
static uint64_t now_ns(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec;}
/* Guest clear and app lifecycle are independent publishers. A delayed
 * publisher must never overwrite a newer clear boundary with an older
 * write_frame snapshot. The callback remains the sole ring consumer. */
static void aa_clear_to(SeAudioBackend64*p,uint64_t boundary){
 uint64_t old=atomic_load_explicit(&p->clear_epoch,memory_order_relaxed);
 while(old<boundary&&!atomic_compare_exchange_weak_explicit(&p->clear_epoch,&old,boundary,memory_order_release,memory_order_relaxed)){}
}
static int aa_resolve(SeAudioBackend64*p){
 if(p->aa.resolved)return 1;
 if(p->aa.failed)return 0;
 p->aa.lib=dlopen("libaaudio.so",RTLD_NOW|RTLD_LOCAL);
 if(!p->aa.lib){p->aa.failed=1;return 0;}
 *(void**)&p->aa.create_builder=dlsym(p->aa.lib,"AAudio_createStreamBuilder");
 *(void**)&p->aa.set_rate=dlsym(p->aa.lib,"AAudioStreamBuilder_setSampleRate");
 *(void**)&p->aa.set_channels=dlsym(p->aa.lib,"AAudioStreamBuilder_setChannelCount");
 *(void**)&p->aa.set_format=dlsym(p->aa.lib,"AAudioStreamBuilder_setFormat");
 *(void**)&p->aa.open=dlsym(p->aa.lib,"AAudioStreamBuilder_openStream");
 *(void**)&p->aa.builder_delete=dlsym(p->aa.lib,"AAudioStreamBuilder_delete");
 *(void**)&p->aa.start=dlsym(p->aa.lib,"AAudioStream_requestStart");
 *(void**)&p->aa.pause=dlsym(p->aa.lib,"AAudioStream_requestPause");
 *(void**)&p->aa.flush=dlsym(p->aa.lib,"AAudioStream_requestFlush");
 *(void**)&p->aa.close=dlsym(p->aa.lib,"AAudioStream_close");
 *(void**)&p->aa.write=dlsym(p->aa.lib,"AAudioStream_write");
 *(void**)&p->aa.get_rate=dlsym(p->aa.lib,"AAudioStream_getSampleRate");
 *(void**)&p->aa.get_channels=dlsym(p->aa.lib,"AAudioStream_getChannelCount");
 *(void**)&p->aa.get_format=dlsym(p->aa.lib,"AAudioStream_getFormat");
 *(void**)&p->aa.get_buffer_frames=dlsym(p->aa.lib,"AAudioStream_getBufferSizeInFrames");
 *(void**)&p->aa.get_state=dlsym(p->aa.lib,"AAudioStream_getState");
 *(void**)&p->aa.get_timestamp=dlsym(p->aa.lib,"AAudioStream_getTimestamp");
 if(p->aa.create_builder&&p->aa.set_rate&&p->aa.set_channels&&p->aa.set_format&&p->aa.open&&p->aa.builder_delete&&p->aa.start&&p->aa.pause&&p->aa.flush&&p->aa.close&&p->aa.write&&p->aa.get_rate&&p->aa.get_channels&&p->aa.get_format&&p->aa.get_buffer_frames&&p->aa.get_state&&p->aa.get_timestamp){p->aa.resolved=1;return 1;}
 p->aa.failed=1;return 0;
}
static int aa_open(SeAudioBackend64*p,const SeAudioFormat64*f){
 if(!aa_resolve(p))return 0;
 AAudioStreamBuilder*b=NULL;
 if(p->aa.create_builder(&b)!=AAUDIO_OK||!b)return 0;
 p->aa.set_rate(b,(int32_t)f->rate);p->aa.set_channels(b,(int32_t)f->channels);p->aa.set_format(b,AAUDIO_FORMAT_PCM_FLOAT);
 AAudioStream*s=0;
 aaudio_result_t r=p->aa.open(b,&s);
 p->aa.builder_delete(b);
 if(r!=AAUDIO_OK||!s)return 0;
 /* Only the exact requested stream is served; anything else (including a
  * device-less or permission-less open) falls back to the null sink. */
 if(p->aa.get_rate(s)!=(int32_t)f->rate||p->aa.get_channels(s)!=(int32_t)f->channels||p->aa.get_format(s)!=AAUDIO_FORMAT_PCM_FLOAT){p->aa.close(s);return 0;}
 p->stream=s;p->submitted=0;p->first_write_ns=0;
 return 1;
}
/* SE64_ANDROID_AUDIO=aaudio: callback transport. Legacy direct-write mode
 * below is retained for compatibility, but is never selected by this opt-in. */
static aaudio_data_callback_result_t aa_data(AAudioStream*s,void*user,void*data,int32_t n){
 (void)s;SeAudioBackend64*p=user;if(n<=0)return AAUDIO_CALLBACK_RESULT_CONTINUE;
 float*out=data;uint32_t ch=p->endpoint_channels;
 uint64_t r=atomic_load_explicit(&p->read_frame,memory_order_relaxed);
 /* Clear publication follows its producer position. Acquire it BEFORE the
  * write snapshot so clear_to cannot be newer than that snapshot. */
 uint64_t clear_to=atomic_load_explicit(&p->clear_epoch,memory_order_acquire);
 uint64_t w=atomic_load_explicit(&p->write_frame,memory_order_acquire);
 if(clear_to>r)r=clear_to;
 uint64_t take=w-r;if(take>(uint32_t)n)take=(uint32_t)n;
 int run=atomic_load_explicit(&p->want_running,memory_order_acquire)&&atomic_load_explicit(&p->app_active,memory_order_acquire);
 if(!run)take=0;
 for(uint64_t f=0;f<take;f++)memcpy(out+f*ch,p->ring+((r+f)&8191)*ch,ch*sizeof(float));
 memset(out+take*ch,0,((uint32_t)n-take)*ch*sizeof(float));
 if(run&&take<(uint32_t)n){atomic_fetch_add_explicit(&p->underrun_frames,(uint32_t)n-take,memory_order_relaxed);atomic_fetch_add_explicit(&p->underruns,1,memory_order_relaxed);}
 atomic_store_explicit(&p->read_frame,r+take,memory_order_release);
 atomic_fetch_add_explicit(&p->callbacks,1,memory_order_relaxed);
 return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void aa_error(AAudioStream*s,void*user,aaudio_result_t error){
 (void)s;SeAudioBackend64*p=user;
 atomic_store_explicit(&p->callback_error,error?error:AAUDIO_ERROR_DISCONNECTED,memory_order_release);
}
static int aa_callback_resolve(SeAudioBackend64*p){
 if(!aa_resolve(p))return 0;
#define AA_RESOLVE(field,name) *(void**)&p->aa.field=dlsym(p->aa.lib,#name);if(!p->aa.field)return 0
 AA_RESOLVE(stop,AAudioStream_requestStop);
 AA_RESOLVE(set_performance,AAudioStreamBuilder_setPerformanceMode);
 AA_RESOLVE(set_sharing,AAudioStreamBuilder_setSharingMode);
 AA_RESOLVE(set_direction,AAudioStreamBuilder_setDirection);
 AA_RESOLVE(set_data_callback,AAudioStreamBuilder_setDataCallback);
 AA_RESOLVE(set_error_callback,AAudioStreamBuilder_setErrorCallback);
 AA_RESOLVE(get_device,AAudioStream_getDeviceId);
 AA_RESOLVE(get_performance,AAudioStream_getPerformanceMode);
 AA_RESOLVE(get_sharing,AAudioStream_getSharingMode);
 AA_RESOLVE(set_mask,AAudioStreamBuilder_setChannelMask);
 /* AAudio API 26+. Keep optional so older compatible vendors still open. */
 *(void**)&p->aa.get_xrun_count=dlsym(p->aa.lib,"AAudioStream_getXRunCount");
#undef AA_RESOLVE
 return 1;
}
/* Opt-in SE64_AAUDIO_BUFFER_BURSTS=1..64|max (audiostutter1 + qolfix): request
 * n x framesPerBurst device frames (or full stream capacity for "max"), clamped
 * to the stream capacity, and log the outcome. Unset/invalid = no extra symbol
 * lookup and no call at all, so the default open is byte-identical. Failure
 * keeps the opened buffer. */
static int aa_buffer_bursts64(SeAudioBackend64*p,AAudioStream*s,int buffer){
 const char*v=getenv("SE64_AAUDIO_BUFFER_BURSTS");if(!v||!*v)return buffer;
 int is_max=!strcmp(v,"max");long n=0;
 if(!is_max){char*end=NULL;if(v[0]<'0'||v[0]>'9'){fprintf(stderr,"se64-aaudio buffer_bursts invalid=%s ignored\n",v);return buffer;}
  n=strtol(v,&end,10);if(*end||n<1||n>64){fprintf(stderr,"se64-aaudio buffer_bursts invalid=%s ignored\n",v);return buffer;}}
 aaudio_result_t(*set_size)(AAudioStream*,int32_t);int32_t(*burst)(AAudioStream*);int32_t(*capacity)(AAudioStream*);
 *(void**)&set_size=dlsym(p->aa.lib,"AAudioStream_setBufferSizeInFrames");
 *(void**)&burst=dlsym(p->aa.lib,"AAudioStream_getFramesPerBurst");
 *(void**)&capacity=dlsym(p->aa.lib,"AAudioStream_getBufferCapacityInFrames");
 if(!set_size||!burst||!capacity){fprintf(stderr,"se64-aaudio buffer_bursts=%s unavailable buffer=%d\n",v,buffer);return buffer;}
 int32_t b=burst(s),cap=capacity(s);
 if(b<=0||cap<=0){fprintf(stderr,"se64-aaudio buffer_bursts=%s burst=%d capacity=%d refused buffer=%d\n",v,b,cap,buffer);return buffer;}
 int64_t want=is_max?(int64_t)cap:(int64_t)n*b;
 if(want>cap)want=cap;
 aaudio_result_t rc=set_size(s,(int32_t)want);int32_t now=p->aa.get_buffer_frames(s);
 fprintf(stderr,"se64-aaudio buffer_bursts=%s burst=%d capacity=%d requested=%lld rc=%d buffer=%d previous=%d\n",v,b,cap,(long long)want,rc,now,buffer);
 return now>0?now:buffer;
}
static aaudio_performance_mode_t aa_want_performance64(SeAudioBackend64*p){
 const char*v=getenv("SE64_AAUDIO_PERFORMANCE");
 if(v&&!strcmp(v,"none"))return AAUDIO_PERFORMANCE_MODE_NONE;
 if(v&&!strcmp(v,"low_latency"))return AAUDIO_PERFORMANCE_MODE_LOW_LATENCY;
 return p->aa_force_normal_perf?AAUDIO_PERFORMANCE_MODE_NONE:AAUDIO_PERFORMANCE_MODE_LOW_LATENCY;
}
static int aa_callback_open(SeAudioBackend64*p){
 AAudioStreamBuilder*b=NULL;AAudioStream*s=NULL;
 if(p->aa.create_builder(&b)!=AAUDIO_OK||!b)return 0;
 p->aa.set_direction(b,AAUDIO_DIRECTION_OUTPUT);
 p->aa.set_performance(b,aa_want_performance64(p));
 p->aa.set_sharing(b,AAUDIO_SHARING_MODE_SHARED);
 p->aa.set_format(b,AAUDIO_FORMAT_PCM_FLOAT);p->aa.set_rate(b,48000);
 /* Request stereo/48k for the declared logical endpoint. If Android
  * negotiates another supported layout, conversion stays native: the guest
  * still sees stereo/48k/mask 3. Freeze that physical format on reconnect. */
 if(p->endpoint_channels==6)p->aa.set_mask(b,AAUDIO_CHANNEL_5POINT1);
 else p->aa.set_channels(b,p->endpoint_channels?(int32_t)p->endpoint_channels:2);
 p->aa.set_data_callback(b,aa_data,p);p->aa.set_error_callback(b,aa_error,p);
 int rc=p->aa.open(b,&s);p->aa.builder_delete(b);
 if(rc!=AAUDIO_OK||!s)return 0;
 int ch=p->aa.get_channels(s),rate=p->aa.get_rate(s),buffer=p->aa.get_buffer_frames(s);
 if(buffer<=0||(ch!=1&&ch!=2&&ch!=6)||rate!=48000||p->aa.get_format(s)!=AAUDIO_FORMAT_PCM_FLOAT||
    p->aa.get_sharing(s)!=AAUDIO_SHARING_MODE_SHARED||(p->endpoint_channels&&ch!=(int)p->endpoint_channels)){
  fprintf(stderr,"se64-aaudio rejected rate=%d channels=%d shared=%d\n",rate,ch,p->aa.get_sharing(s));p->aa.close(s);return 0;
 }
 if(ch==6&&!p->endpoint_channels){p->aa.close(s);p->endpoint_channels=6;p->endpoint_rate=(uint32_t)rate;return aa_callback_open(p);}
 buffer=aa_buffer_bursts64(p,s,buffer);
 atomic_store_explicit(&p->endpoint_buffer_frames,(uint32_t)buffer,memory_order_release);
 p->stream=s;p->aa_open_ns=now_ns();if(!p->endpoint_channels){p->endpoint_channels=(uint32_t)ch;p->endpoint_rate=(uint32_t)rate;}
 atomic_fetch_add_explicit(&p->stream_opens,1,memory_order_relaxed);
 fprintf(stderr,"se64-aaudio opened rate=%d channels=%d format=float shared=%d performance=%d device=%d buffer=%d\n",rate,ch,p->aa.get_sharing(s),p->aa.get_performance(s),p->aa.get_device(s),p->aa.get_buffer_frames(s));
 return 1;
}
static void*aa_service(void*arg){
 se_core_plan_thread64(SE_CORE_AUDIO64);
 SeAudioBackend64*p=arg;int ok=aa_callback_open(p),started=0;
 uint32_t last_lifecycle=SE_APP_ACTIVE64;se_app_lifecycle_read64(&p->lifecycle,&last_lifecycle);
 pthread_mutex_lock(&p->control);p->initial_ok=ok;p->ready=1;pthread_cond_signal(&p->ready_cond);pthread_mutex_unlock(&p->control);
 if(!ok)return NULL;
 atomic_store_explicit(&p->healthy,1,memory_order_release);
 uint64_t retry=0;
 while(!atomic_load_explicit(&p->service_stop,memory_order_acquire)){
  int err=atomic_exchange_explicit(&p->callback_error,0,memory_order_acq_rel);
  if(err&&p->stream){
   uint64_t lived_ns=p->aa_open_ns?now_ns()-p->aa_open_ns:0;
   if(lived_ns<30000000000ull)p->aa_rapid_disconnects++;
   else p->aa_rapid_disconnects=1;
   fprintf(stderr,"se64-aaudio disconnected error=%d lived_ms=%llu rapid=%u; reopening on service thread\n",err,(unsigned long long)(lived_ns/1000000ull),p->aa_rapid_disconnects);
   if(!p->aa_force_normal_perf&&p->aa_rapid_disconnects>=2){
    const char*perf_env=getenv("SE64_AAUDIO_PERFORMANCE");
    if(!perf_env||strcmp(perf_env,"low_latency")){
     p->aa_force_normal_perf=1;
     fprintf(stderr,"se64-aaudio fallback performance=NONE after %u rapid disconnects\n",p->aa_rapid_disconnects);
    }
   }
   atomic_store_explicit(&p->healthy,0,memory_order_release);p->aa.stop(p->stream);p->aa.close(p->stream);p->stream=NULL;started=0;
   /* close has quiesced the callback. Discard stale queued audio as consumer;
    * producer write_frame is never reset or modified by this thread. */
   atomic_store_explicit(&p->read_frame,atomic_load_explicit(&p->write_frame,memory_order_acquire),memory_order_release);
   retry=now_ns()+250000000;
  }
  if(!p->stream&&now_ns()>=retry){
   if(aa_callback_open(p)){atomic_fetch_add_explicit(&p->reconnects,1,memory_order_relaxed);atomic_store_explicit(&p->healthy,1,memory_order_release);}
   else retry=now_ns()+250000000;
  }
  uint32_t lifecycle=0;
  if(se_app_lifecycle_read64(&p->lifecycle,&lifecycle)<0){
   /* Corrupt configured transport fails closed and stays observable. No
    * callback or UI thread closes an AAudio stream. */
   if(atomic_exchange_explicit(&p->app_active,0,memory_order_acq_rel))fprintf(stderr,"se64-aaudio invalid lifecycle transport; output suspended\n");
  }else{
   int active=se_app_lifecycle_active_word64(lifecycle);
   if(lifecycle!=last_lifecycle){
    /* Callback is the sole consumer. Publish a clear boundary instead of
     * racing its read_frame while requestPause is still asynchronous. */
    aa_clear_to(p,atomic_load_explicit(&p->write_frame,memory_order_acquire));
    fprintf(stderr,"se64-aaudio lifecycle generation=%u active=%d\n",lifecycle>>3,active);last_lifecycle=lifecycle;
   }
   atomic_store_explicit(&p->app_active,active,memory_order_release);
  }
  if(p->stream){int want=atomic_load_explicit(&p->want_running,memory_order_acquire)&&atomic_load_explicit(&p->app_active,memory_order_acquire);
   if(want!=started){int rc=want?p->aa.start(p->stream):p->aa.pause(p->stream);if(rc<0)atomic_store_explicit(&p->callback_error,rc,memory_order_release);else{started=want;if(want)atomic_fetch_add_explicit(&p->stream_starts,1,memory_order_relaxed);}}
   if(p->stream&&p->aa.get_xrun_count){int32_t count=p->aa.get_xrun_count(p->stream);if(count>=0){atomic_store_explicit(&p->xrun_count_available,1,memory_order_relaxed);atomic_store_explicit(&p->xruns,(uint32_t)count,memory_order_relaxed);}}
  }
  struct timespec nap={0,5000000};nanosleep(&nap,NULL);
 }
 if(p->stream){p->aa.stop(p->stream);p->aa.close(p->stream);p->stream=NULL;}
 fprintf(stderr,"se64-aaudio closed callbacks=%llu underruns=%llu underrun_frames=%llu overruns=%llu reconnects=%llu opens=%llu starts=%llu queue_submissions=%llu submitted_frames=%llu xruns=%llu xrun_count_available=%d\n",
 (unsigned long long)atomic_load(&p->callbacks),(unsigned long long)atomic_load(&p->underruns),(unsigned long long)atomic_load(&p->underrun_frames),(unsigned long long)atomic_load(&p->overruns),(unsigned long long)atomic_load(&p->reconnects),(unsigned long long)atomic_load(&p->stream_opens),(unsigned long long)atomic_load(&p->stream_starts),(unsigned long long)atomic_load(&p->queue_submissions),(unsigned long long)atomic_load(&p->write_frame),(unsigned long long)atomic_load(&p->xruns),atomic_load(&p->xrun_count_available));
 return NULL;
}
static int aa_callback_init(SeAudioBackend64*p){
 if(se_app_lifecycle_open64(&p->lifecycle)<0){fprintf(stderr,"se64-aaudio cannot map configured lifecycle transport\n");return 0;}
 uint32_t lifecycle=0;if(se_app_lifecycle_read64(&p->lifecycle,&lifecycle)<0)return 0;
 atomic_store(&p->app_active,se_app_lifecycle_active_word64(lifecycle));
 if(!aa_callback_resolve(p))return 0;
 /* These atomics are required to be lock-free on the actual target. */
 if(!atomic_is_lock_free(&p->read_frame)||!atomic_is_lock_free(&p->callback_error))return 0;
 p->ready=p->initial_ok=0;p->endpoint_channels=p->endpoint_rate=0;
 p->aa_rapid_disconnects=0;p->aa_force_normal_perf=0;p->aa_open_ns=0;
 atomic_store(&p->service_stop,0);atomic_store(&p->want_running,0);atomic_store(&p->healthy,0);atomic_store(&p->callback_error,0);
 atomic_store(&p->read_frame,0);atomic_store(&p->write_frame,0);atomic_store(&p->clear_epoch,0);
 atomic_store(&p->stream_opens,0);atomic_store(&p->stream_starts,0);atomic_store(&p->queue_submissions,0);atomic_store(&p->xruns,0);atomic_store(&p->xrun_count_available,0);
 atomic_store(&p->underrun_frames,0);atomic_store(&p->underruns,0);atomic_store(&p->overruns,0);atomic_store(&p->reconnects,0);atomic_store(&p->callbacks,0);
 if(pthread_create(&p->service,NULL,aa_service,p))return 0;
 pthread_mutex_lock(&p->control);while(!p->ready)pthread_cond_wait(&p->ready_cond,&p->control);int ok=p->initial_ok;pthread_mutex_unlock(&p->control);
 if(!ok){pthread_join(p->service,NULL);return 0;}p->callback_mode=1;return 1;
}
static void aa_callback_destroy(SeAudioBackend64*p){
 if(!p->callback_mode)return;atomic_store_explicit(&p->service_stop,1,memory_order_release);pthread_join(p->service,NULL);p->callback_mode=0;
}
/* ITU-style Lo/Ro: -3.0103 dB center/surround, LFE excluded from fold-down.
 * Mono is 0.5*(Lo+Ro). Only final endpoint samples are saturated to [-1,+1];
 * no limiter, normalization or intermediate clipping. 5.1 pass-through keeps
 * LFE. Input is Windows channel order FL FR FC LFE BL BR. */
static void aa_convert_frame(const float*in,uint32_t src,float*out,uint32_t dst){
 const double k=0.7071067811865475244;double l,r,v[6]={0};
 if(src==6){l=(double)in[0]+k*in[2]+k*in[4];r=(double)in[1]+k*in[2]+k*in[5];}
 else{l=in[0];r=src==1?in[0]:in[1];}
 if(dst==1)v[0]=0.5*(l+r);
 else if(dst==2){v[0]=l;v[1]=r;}
 else{for(unsigned j=0;j<6;j++)v[j]=src==6?in[j]:0;if(src==1)v[2]=in[0];else if(src==2){v[0]=in[0];v[1]=in[1];}}
 for(uint32_t j=0;j<dst;j++)out[j]=(float)(v[j]>1?1:v[j]<-1?-1:v[j]);
}
static int aa_callback_queue(SeAudioBackend64*p,const float*in,uint32_t frames){
 uint32_t src=p->format.channels,dst=p->endpoint_channels;
 uint32_t lifecycle=0;if(se_app_lifecycle_read64(&p->lifecycle,&lifecycle)<0)return SE_AUDIO_NATIVE;
 if(!se_app_lifecycle_active_word64(lifecycle)){
  for(uint64_t i=0;i<(uint64_t)frames*src;i++)if(!isfinite(in[i]))return SE_AUDIO_UNSUPPORTED;
  return SE_AUDIO_OK; /* host output suppressed; guest mixer still advances */
 }
 uint64_t w=atomic_load_explicit(&p->write_frame,memory_order_relaxed),r=atomic_load_explicit(&p->read_frame,memory_order_acquire);
 if(frames>p->ring_limit||w-r>p->ring_limit-frames){atomic_fetch_add_explicit(&p->overruns,1,memory_order_relaxed);return SE_AUDIO_LIMIT;}
 for(uint64_t i=0;i<(uint64_t)frames*src;i++)if(!isfinite(in[i]))return SE_AUDIO_UNSUPPORTED;
 for(uint32_t f=0;f<frames;f++)aa_convert_frame(in+(size_t)f*src,src,p->ring+((w+f)&8191)*dst,dst);
 atomic_store_explicit(&p->write_frame,w+frames,memory_order_release);atomic_fetch_add_explicit(&p->queue_submissions,1,memory_order_relaxed);return SE_AUDIO_OK;
}
static void aa_drop(SeAudioBackend64*p){if(p->stream){p->aa.close(p->stream);p->stream=0;}p->submitted=0;p->first_write_ns=0;}
/* Frames consumed by the endpoint so far. The AAudio timestamp is used when
 * the device reports one; otherwise bounded elapsed-time accounting. The
 * result only feeds the queue_limit bound, never guest state. */
static uint64_t aa_played(SeAudioBackend64*p){
 int64_t pos=0,time_ns=0;
 if(p->stream&&p->aa.get_timestamp(p->stream,CLOCK_MONOTONIC,&pos,&time_ns)==AAUDIO_OK&&pos>0)return (uint64_t)pos<=p->submitted?(uint64_t)pos:p->submitted;
 if(!p->first_write_ns)return 0;
 uint64_t elapsed=now_ns()-p->first_write_ns,rate=p->format.rate;
 uint64_t est=(elapsed/1000000000ull)*rate+(elapsed%1000000000ull)*rate/1000000000ull;
 return est>p->submitted?p->submitted:est;
}
static uint64_t aa_queued_bytes(SeAudioBackend64*p){uint64_t played=aa_played(p);return (p->submitted>played?p->submitted-played:0)*(uint64_t)p->format.channels*4;}
#endif
static void close_sink(SeAudioBackend64*p){
#ifndef __ANDROID__
 if(p->sink==SE_AUDIO_SINK_PLATFORM&&p->device){SDL_CloseAudioDevice(p->device);p->device=0;memset(&p->spec,0,sizeof(p->spec));}
#else
 if(p->callback_mode){atomic_store(&p->want_running,0);aa_clear_to(p,atomic_load(&p->write_frame));}
 else if(p->sink==SE_AUDIO_SINK_PLATFORM&&p->stream)aa_drop(p);
#endif
 p->sink=SE_AUDIO_SINK_NONE;p->running=0;memset(&p->format,0,sizeof(p->format));
}
SeAudioBackend64*se_audio_backend_new64(uint64_t base){
 if(base<=UINT32_MAX||(base&65535)||base>UINT64_MAX-65536)return NULL;
 SeAudioBackend64*p=calloc(1,sizeof(*p));if(!p)return NULL;if(pthread_mutex_init(&p->gate,NULL)){free(p);return NULL;}p->base=base;
#ifdef __ANDROID__
 if(pthread_mutex_init(&p->control,NULL)){pthread_mutex_destroy(&p->gate);free(p);return NULL;}
 if(pthread_cond_init(&p->ready_cond,NULL)){pthread_mutex_destroy(&p->control);pthread_mutex_destroy(&p->gate);free(p);return NULL;}
#endif
 return p;
}
int se_audio_backend_delete64(SeAudioBackend64*p){if(!p)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);if(p->refs){pthread_mutex_unlock(&p->gate);return SE_AUDIO_BUSY;}pthread_mutex_unlock(&p->gate);pthread_mutex_destroy(&p->gate);
#ifdef __ANDROID__
 aa_callback_destroy(p);se_app_lifecycle_close64(&p->lifecycle);pthread_cond_destroy(&p->ready_cond);pthread_mutex_destroy(&p->control);
 if(p->aa.lib)dlclose(p->aa.lib);
#endif
 free(p);return 0;}
int se_audio_engine_create64(SeAudioBackend64*p,uint64_t*out){
 if(!p||!out)return SE_AUDIO_ARGUMENT;*out=0;pthread_mutex_lock(&p->gate);int rc=0;
 if(p->refs)rc=SE_AUDIO_BUSY;
 else if(p->generation>=(UINT64_MAX-p->base)/65536)rc=SE_AUDIO_LIMIT;
 else{
  /* The standalone Android driver overrides libmain's SDL dummy setting with
   * se64-none. Honor the same explicit no-platform profile on both targets,
   * plus SE64_AUDIO_OUTPUT=null for headless/world-host runs (zero device open). */
  const char*driver=getenv("SDL_AUDIODRIVER");p->profile_null=driver&&!strcmp(driver,"se64-none");
  const char*audio_out=getenv("SE64_AUDIO_OUTPUT");if(audio_out&&!strcmp(audio_out,"null"))p->profile_null=1;
#ifdef __ANDROID__
  const char*mode=getenv("SE64_ANDROID_AUDIO");
  /* Diagnostic output-only A/B. Preserve the callback endpoint and 1/2/6
   * channel graph, but discard PCM without loading AAudio or starting any
   * transport thread. The ordinary mixer clock still paces guest processing. */
  p->null_output=mode&&!strcmp(mode,"null");
  if(p->null_output)p->profile_null=1;
  if(!p->force_null&&!p->profile_null&&mode&&!strcmp(mode,"aaudio")&&!aa_callback_init(p))rc=SE_AUDIO_NATIVE;
#endif
#ifndef __ANDROID__
  if(!p->force_null&&!p->profile_null){if(SDL_InitSubSystem(SDL_INIT_AUDIO))rc=SE_AUDIO_NATIVE;else p->subsystem_owned=1;}
#endif
 }
 if(!rc){p->token=p->base+(++p->generation)*65536;p->refs=1;*out=p->token;}
 pthread_mutex_unlock(&p->gate);return rc;
}
int se_audio_engine_addref64(SeAudioBackend64*p,uint64_t h,uint32_t*out){if(!p||!out)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=!valid(p,h)?SE_AUDIO_HANDLE:p->refs==UINT32_MAX?SE_AUDIO_LIMIT:0;if(!rc)*out=++p->refs;pthread_mutex_unlock(&p->gate);return rc;}
int se_audio_engine_release64(SeAudioBackend64*p,uint64_t h,uint32_t*out){if(!p||!out)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=valid(p,h)?0:SE_AUDIO_HANDLE;if(!rc){*out=--p->refs;if(!p->refs){close_sink(p);p->token=0;
#ifdef __ANDROID__
 aa_callback_destroy(p);
#endif
#ifndef __ANDROID__
 if(p->subsystem_owned){SDL_QuitSubSystem(SDL_INIT_AUDIO);p->subsystem_owned=0;}
#endif
 }}pthread_mutex_unlock(&p->gate);return rc;}
int se_audio_force_null_sink64(SeAudioBackend64*p,int enable){if(!p||(enable&~1))return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=p->sink!=SE_AUDIO_SINK_NONE?SE_AUDIO_BUSY:0;if(!rc)p->force_null=enable;pthread_mutex_unlock(&p->gate);return rc;}
int se_audio_sink_kind64(SeAudioBackend64*p,uint64_t h,int32_t*out){if(!p||!out)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=valid(p,h)?0:SE_AUDIO_HANDLE;if(!rc)*out=p->sink;pthread_mutex_unlock(&p->gate);return rc;}
int se_audio_device_count64(SeAudioBackend64*p,uint64_t h,int32_t*out){if(!p||!out)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=valid(p,h)?0:SE_AUDIO_HANDLE;
#ifdef __ANDROID__
 /* AAudio deliberately opens Android's default output route (device ID 0).
  * It has no device enumeration API without the JVM, but the default route is
  * a single usable logical endpoint for XAudio2's device list. */
 if(!rc)*out=p->profile_null?0:p->force_null?-1:1;
#else
 if(!rc)*out=p->profile_null?0:p->force_null?-1:SDL_GetNumAudioDevices(0);
#endif
 pthread_mutex_unlock(&p->gate);return rc;}
int se_audio_device_name64(SeAudioBackend64*p,uint64_t h,uint32_t i,char*out,uint32_t cap){if(!p||!out||!cap)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=SE_AUDIO_HANDLE;if(valid(p,h)){
#ifdef __ANDROID__
  rc=SE_AUDIO_UNSUPPORTED; /* no enumeration, so no name to report */
#else
  if(i>INT_MAX)rc=SE_AUDIO_ARGUMENT;else if(p->force_null||p->profile_null)rc=SE_AUDIO_UNSUPPORTED;else{const char*n=SDL_GetAudioDeviceName((int)i,0);rc=!n?SE_AUDIO_NATIVE:strlen(n)>=cap?SE_AUDIO_LIMIT:0;if(!rc)memcpy(out,n,strlen(n)+1);}
#endif
 }pthread_mutex_unlock(&p->gate);return rc;}
int se_audio_open64(SeAudioBackend64*p,uint64_t h,const char*name,const SeAudioFormat64*f){
 if(!p||!f)return SE_AUDIO_ARGUMENT;
 if(f->format!=SE_AUDIO_FLOAT32_LE||(f->channels!=1&&f->channels!=2
#ifdef __ANDROID__
 &&f->channels!=6
#endif
 )||(f->rate!=44100&&f->rate!=48000)||!f->queue_limit_bytes||f->queue_limit_bytes>16*1024*1024||f->queue_limit_bytes%(f->channels*4))return SE_AUDIO_UNSUPPORTED;
 pthread_mutex_lock(&p->gate);int rc=0;
 if(!valid(p,h))rc=SE_AUDIO_HANDLE;
 else if(p->sink!=SE_AUDIO_SINK_NONE)rc=SE_AUDIO_BUSY;
#ifdef __ANDROID__
 else if(f->channels==6&&!p->callback_mode&&!p->null_output)rc=SE_AUDIO_UNSUPPORTED;
#endif
 else if(p->force_null||p->profile_null){p->format=*f;p->sink=SE_AUDIO_SINK_NULL;
#ifdef __ANDROID__
  if(p->null_output){p->ring_limit=f->queue_limit_bytes/(f->channels*4);if(p->ring_limit>8192)p->ring_limit=8192;}
#endif
 } /* explicit profile: no platform calls */
 else{
#ifndef __ANDROID__
  SDL_AudioSpec desired={0},have={0};desired.freq=(int)f->rate;desired.channels=(Uint8)f->channels;desired.format=AUDIO_F32LSB;desired.samples=512;
  SDL_AudioDeviceID dev=SDL_OpenAudioDevice(name,0,&desired,&have,0);
  if(!dev)rc=name?SE_AUDIO_NATIVE:0; /* only the default device falls back */
  else if(have.freq!=desired.freq||have.channels!=desired.channels||have.format!=desired.format){SDL_CloseAudioDevice(dev);rc=name?SE_AUDIO_UNSUPPORTED:0;}
  else{p->device=dev;p->spec=have;p->format=*f;p->sink=SE_AUDIO_SINK_PLATFORM;}
  if(!rc&&p->sink==SE_AUDIO_SINK_NONE){p->format=*f;p->sink=SE_AUDIO_SINK_NULL;}
#else
  if(p->callback_mode){if(name||f->rate!=48000)rc=SE_AUDIO_UNSUPPORTED;else{p->format=*f;p->ring_limit=f->queue_limit_bytes/(f->channels*4);if(p->ring_limit>8192)p->ring_limit=8192;p->sink=SE_AUDIO_SINK_PLATFORM;}}
  else if(name)rc=SE_AUDIO_UNSUPPORTED; /* a named device cannot be honored and is never silently replaced */
  else if(aa_open(p,f)){p->format=*f;p->sink=SE_AUDIO_SINK_PLATFORM;}
  else{p->format=*f;p->sink=SE_AUDIO_SINK_NULL;}
#endif
 }
 pthread_mutex_unlock(&p->gate);return rc;
}
static int pause_sink(SeAudioBackend64*p,uint64_t h,int pause){
 if(!p)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=valid(p,h)&&p->sink!=SE_AUDIO_SINK_NONE?0:SE_AUDIO_HANDLE;
 if(!rc){
#ifndef __ANDROID__
  if(p->sink==SE_AUDIO_SINK_PLATFORM){SDL_PauseAudioDevice(p->device,pause);SDL_AudioStatus expected=pause?SDL_AUDIO_PAUSED:SDL_AUDIO_PLAYING;if(SDL_GetAudioDeviceStatus(p->device)!=expected)rc=SE_AUDIO_NATIVE;}
#else
  if(p->callback_mode){atomic_store_explicit(&p->want_running,pause?0:1,memory_order_release);}
  else if(p->sink==SE_AUDIO_SINK_PLATFORM){
   aaudio_result_t r=pause?p->aa.pause(p->stream):p->aa.start(p->stream);
   if(r<0){ /* device lost: keep the graph running on the null sink */
    aa_drop(p);p->sink=SE_AUDIO_SINK_NULL;p->running=0;
   }
  }
#endif
  if(!rc)p->running=pause?0:1;
 }
 pthread_mutex_unlock(&p->gate);return rc;
}
int se_audio_start64(SeAudioBackend64*p,uint64_t h){return pause_sink(p,h,0);}
int se_audio_stop64(SeAudioBackend64*p,uint64_t h){return pause_sink(p,h,1);}
int se_audio_queue64(SeAudioBackend64*p,uint64_t h,const float*data,uint32_t frames){
 if(!p||!data||!frames)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=0;
 if(!valid(p,h)||p->sink==SE_AUDIO_SINK_NONE)rc=SE_AUDIO_HANDLE;
 else{
#ifndef __ANDROID__
  if(p->sink==SE_AUDIO_SINK_PLATFORM){
   uint64_t bytes=(uint64_t)frames*p->format.channels*4;uint32_t queued=SDL_GetQueuedAudioSize(p->device);
   if(bytes>UINT32_MAX||bytes>p->format.queue_limit_bytes||queued>p->format.queue_limit_bytes-bytes)rc=SE_AUDIO_LIMIT;
   else if(SDL_QueueAudio(p->device,data,(Uint32)bytes))rc=SE_AUDIO_NATIVE;
  }
#else
  if(p->callback_mode)rc=aa_callback_queue(p,data,frames);
  else if(p->sink==SE_AUDIO_SINK_PLATFORM){
   uint64_t bytes=(uint64_t)frames*p->format.channels*4;uint64_t queued=aa_queued_bytes(p);
   if(bytes>p->format.queue_limit_bytes||queued>p->format.queue_limit_bytes-bytes)rc=SE_AUDIO_LIMIT;
   else{
    /* Bounded wait: the caller (XAudio2 mixer thread) holds the audio lock
     * across this call, so an unbounded block would stall guest turns. */
    int32_t written=p->aa.write(p->stream,data,(int32_t)frames,2000000ll);
    if(written<0){aa_drop(p);p->sink=SE_AUDIO_SINK_NULL;p->running=0;} /* transport lost: frame dropped, sink fell back */
    else if(written>0){if(!p->first_write_ns)p->first_write_ns=now_ns();p->submitted+=(uint64_t)written;}
   }
  }
#endif
  /* null sink: frames are accepted and discarded; queued_bytes stays 0 */
 }
 pthread_mutex_unlock(&p->gate);return rc;
}
int se_audio_clear64(SeAudioBackend64*p,uint64_t h){if(!p)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=valid(p,h)&&p->sink!=SE_AUDIO_SINK_NONE?0:SE_AUDIO_HANDLE;
 if(!rc){
#ifndef __ANDROID__
  if(p->sink==SE_AUDIO_SINK_PLATFORM)SDL_ClearQueuedAudio(p->device);
#else
  if(p->callback_mode)aa_clear_to(p,atomic_load_explicit(&p->write_frame,memory_order_acquire));
  else if(p->sink==SE_AUDIO_SINK_PLATFORM){
   /* AAudio flush only works outside STARTED: pause, drop the buffered data,
    * then resume if the sink was running. Post-flush frame accounting is
    * best-effort (see aa_played). */
   int resume=p->running!=0;
   if(resume)p->aa.pause(p->stream);
   if(p->aa.flush(p->stream)==AAUDIO_OK)p->submitted=aa_played(p);
   if(resume)p->aa.start(p->stream);
  }
#endif
 }
 pthread_mutex_unlock(&p->gate);return rc;}
int se_audio_close64(SeAudioBackend64*p,uint64_t h){if(!p)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=valid(p,h)?0:SE_AUDIO_HANDLE;if(!rc)close_sink(p);pthread_mutex_unlock(&p->gate);return rc;}
int se_audio_state64(SeAudioBackend64*p,uint64_t h,SeAudioState64*out){if(!p||!out)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=valid(p,h)?0:SE_AUDIO_HANDLE;
 if(!rc){
  uint32_t open=p->sink!=SE_AUDIO_SINK_NONE,run=0,queued=0,buffer=0;
#ifndef __ANDROID__
  if(p->sink==SE_AUDIO_SINK_PLATFORM){run=SDL_GetAudioDeviceStatus(p->device)==SDL_AUDIO_PLAYING;queued=SDL_GetQueuedAudioSize(p->device);buffer=p->spec.samples;}
#else
  if(p->callback_mode&&p->sink==SE_AUDIO_SINK_PLATFORM){run=p->running;uint64_t r=atomic_load_explicit(&p->read_frame,memory_order_acquire),w=atomic_load_explicit(&p->write_frame,memory_order_acquire);uint32_t lifecycle=0;int active=se_app_lifecycle_read64(&p->lifecycle,&lifecycle)==0&&se_app_lifecycle_active_word64(lifecycle);queued=active?(uint32_t)((w-r)*p->format.channels*4):0;buffer=p->ring_limit;}
  else if(p->sink==SE_AUDIO_SINK_PLATFORM){aaudio_stream_state_t st=p->aa.get_state(p->stream);run=p->running&&(st==AAUDIO_STREAM_STATE_STARTED||st==AAUDIO_STREAM_STATE_STARTING);queued=(uint32_t)aa_queued_bytes(p);buffer=(uint32_t)(p->aa.get_buffer_frames(p->stream)&INT32_MAX);}
#endif
  else if(p->sink==SE_AUDIO_SINK_NULL){run=p->running;
#ifdef __ANDROID__
   if(p->null_output)buffer=p->ring_limit;
#endif
  }
  *out=(SeAudioState64){p->refs,open,run,queued,p->format.rate,p->format.channels,p->format.format,buffer};
 }
 pthread_mutex_unlock(&p->gate);return rc;}

int se_audio_endpoint64(SeAudioBackend64*p,uint64_t h,SeAudioEndpoint64*out){
 if(!p||!out)return SE_AUDIO_ARGUMENT;pthread_mutex_lock(&p->gate);int rc=valid(p,h)?SE_AUDIO_UNSUPPORTED:SE_AUDIO_HANDLE;
#ifdef __ANDROID__
 if(valid(p,h)&&p->null_output){*out=(SeAudioEndpoint64){.rate=48000,.channels=2,.channel_mask=3,.callback_mode=1};rc=0;}
 else if(valid(p,h)&&p->callback_mode){*out=(SeAudioEndpoint64){.rate=p->endpoint_rate,.channels=p->endpoint_channels,.channel_mask=p->endpoint_channels==1?4:p->endpoint_channels==2?3:63,.callback_mode=1,.device_buffer_frames=atomic_load(&p->endpoint_buffer_frames),
 .underrun_frames=atomic_load(&p->underrun_frames),.underruns=atomic_load(&p->underruns),.overruns=atomic_load(&p->overruns),.reconnects=atomic_load(&p->reconnects),.callbacks=atomic_load(&p->callbacks),.stream_opens=atomic_load(&p->stream_opens),.stream_starts=atomic_load(&p->stream_starts),.queue_submissions=atomic_load(&p->queue_submissions),.submitted_frames=atomic_load(&p->write_frame),.xruns=atomic_load(&p->xruns),.xrun_count_available=atomic_load(&p->xrun_count_available)};rc=0;}
#endif
 pthread_mutex_unlock(&p->gate);return rc;
}
