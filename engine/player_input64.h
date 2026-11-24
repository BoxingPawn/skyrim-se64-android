/* Android shell -> exec-driver physical input companion. The 44-byte XInput
 * v2 file stays unchanged. One serialized producer, one SDL-owner consumer;
 * both map this companion read/write. All atomics are lock-free 32-bit words.
 * Overflow/corruption is an explicit failure, never a silently lost release. */
#ifndef SE64_PLAYER_INPUT64_H
#define SE64_PLAYER_INPUT64_H
#include <stdint.h>
#include <string.h>
#include <stdatomic.h>
#include <sched.h>
#define SE_PLAYER_MAGIC64 UINT32_C(0x50493634)
#define SE_PLAYER_VERSION64 1u
#define SE_PLAYER_CAP64 2048u
#define SE_PLAYER_KEY64 1u
#define SE_PLAYER_MOTION64 2u
#define SE_PLAYER_BUTTON64 3u
#define SE_PLAYER_WHEEL64 4u
typedef struct {uint32_t kind,code;int32_t a,b;uint32_t epoch;} SePlayerEvent64;
typedef struct {
 uint32_t magic,version,capacity,producer_pid;
 _Atomic uint32_t write_index,read_index,failed,focus,focus_epoch,pad_connected;
 SePlayerEvent64 events[SE_PLAYER_CAP64];
} SePlayerInput64;
_Static_assert(ATOMIC_INT_LOCK_FREE==2,"cross-process lock-free input words");
_Static_assert(sizeof(SePlayerEvent64)==20,"player event wire");
_Static_assert(sizeof(SePlayerInput64)==41000,"player companion wire");
static inline void se_player_init64(SePlayerInput64*s,uint32_t pid,int focus,int pad){
 memset(s,0,sizeof *s);s->magic=SE_PLAYER_MAGIC64;s->version=SE_PLAYER_VERSION64;s->capacity=SE_PLAYER_CAP64;s->producer_pid=pid;
 atomic_init(&s->write_index,0);atomic_init(&s->read_index,0);atomic_init(&s->failed,0);
 atomic_init(&s->focus,!!focus);atomic_init(&s->focus_epoch,2);atomic_init(&s->pad_connected,!!pad);
}
static inline int se_player_valid64(const SePlayerInput64*s){return s&&s->magic==SE_PLAYER_MAGIC64&&s->version==SE_PLAYER_VERSION64&&s->capacity==SE_PLAYER_CAP64&&s->producer_pid;}
/* Producer calls under its native mutex, including JNI lifecycle callbacks. */
static inline void se_player_focus64(SePlayerInput64*s,int focus){
 uint32_t f=!!focus;if(atomic_load_explicit(&s->focus,memory_order_acquire)==f)return;
 uint32_t epoch=atomic_load_explicit(&s->focus_epoch,memory_order_relaxed);
 atomic_store_explicit(&s->focus_epoch,epoch+1,memory_order_release);
 atomic_thread_fence(memory_order_seq_cst);
 atomic_store_explicit(&s->focus,f,memory_order_release);
 atomic_store_explicit(&s->focus_epoch,epoch+2,memory_order_release);
}
/* A focus value and its generation must be one coherent snapshot. A parent
 * UI writer can be preempted between stores, just like the XInput writer. */
static inline int se_player_focus_snapshot64(const SePlayerInput64*s,uint32_t*epoch,int*focused){
 if(!se_player_valid64(s)||!epoch||!focused)return -1;
 for(unsigned tries=0;tries<4096;++tries){
  uint32_t a=atomic_load_explicit(&s->focus_epoch,memory_order_acquire);
  if(a&1u){if(tries>=64)sched_yield();continue;}
  int f=!!atomic_load_explicit(&s->focus,memory_order_acquire);
  uint32_t b=atomic_load_explicit(&s->focus_epoch,memory_order_acquire);
  if(a==b){*epoch=a;*focused=f;return 1;}
 }return -1;
}
static inline int se_player_push64(SePlayerInput64*s,SePlayerEvent64 event){
 if(!se_player_valid64(s)||atomic_load_explicit(&s->failed,memory_order_acquire))return -1;
 if(!atomic_load_explicit(&s->focus,memory_order_acquire))return 0;
 uint32_t w=atomic_load_explicit(&s->write_index,memory_order_relaxed),r=atomic_load_explicit(&s->read_index,memory_order_acquire);
 if((uint32_t)(w-r)>=SE_PLAYER_CAP64){atomic_store_explicit(&s->failed,1,memory_order_release);return -1;}
 event.epoch=atomic_load_explicit(&s->focus_epoch,memory_order_acquire);s->events[w%SE_PLAYER_CAP64]=event;
 atomic_store_explicit(&s->write_index,w+1,memory_order_release);return 1;
}
/* Do not advance on sink failure: caller must stop explicitly. */
static inline int se_player_peek64(SePlayerInput64*s,SePlayerEvent64*out){
 if(!se_player_valid64(s)||!out||atomic_load_explicit(&s->failed,memory_order_acquire))return -1;
 uint32_t r=atomic_load_explicit(&s->read_index,memory_order_relaxed),w=atomic_load_explicit(&s->write_index,memory_order_acquire);
 if((uint32_t)(w-r)>SE_PLAYER_CAP64)return -1;if(w==r)return 0;*out=s->events[r%SE_PLAYER_CAP64];return 1;
}
static inline void se_player_consume64(SePlayerInput64*s){atomic_fetch_add_explicit(&s->read_index,1,memory_order_release);}
/* SDL GameController triggers are [0,32767], unlike joystick raw axes.
 * Preserve physical stick/deadzone values; the original game filters them. */
static inline uint8_t se_player_trigger64(int16_t v){return v<=0?0:(uint8_t)((uint32_t)v*255u/32767u);}
static inline int16_t se_player_invert64(int16_t v){return v==INT16_MIN?INT16_MAX:(int16_t)-v;}
#endif
