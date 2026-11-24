/* Native finite Win64 Sleep, with the cooperative execution turn released.
 * Milliseconds are a DWORD. Zero yields; finite positive values use POSIX
 * nanosleep with EINTR retry. INFINITE remains an explicit unsupported stop.
 * Native scheduler/timer resolution is not Windows timing conformance.
 */
#ifndef SE64_SLEEP64_H
#define SE64_SLEEP64_H
#include "execution.h"
#include "time_scale64.h"
#include "livectl_switch64.h"
/* Scaled variant (time_scale64.h): finite guest milliseconds are multiplied
 * by the scale divisor (clamped below the INFINITE sentinel) so a Sleep
 * budget matches the diluted clocks. 0 still only yields and the INFINITE
 * stop, the return-slot validation and the register contract are unchanged. */
/* Opt-in (SE64_SLEEP0_BACKOFF=1): a guest poll loop that calls Sleep(0) back to
 * back (>=16 consecutive calls, each less than 1 ms after the previous one
 * returned) is waiting for another thread/provider; Sleep(0) promises only a
 * yield, so after that point the caller naps 20 us doubling up to 1 ms instead
 * of spinning a whole core (parallel lane: sched_yield loop; serial turn:
 * FIFO handoff loop). Per-thread state; any gap resets it. No guest register,
 * flag or memory effect; the DWORD argument, return-slot validation and the
 * unchanged default (off) are untouched. Returns the nap in microseconds. */
static inline uint64_t se_sleep0_now_ns64(void){struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);return (uint64_t)ts.tv_sec*UINT64_C(1000000000)+(uint64_t)ts.tv_nsec;}
static inline int se_sleep0_backoff_enabled64(void){
 static int enabled=-1;int v=__atomic_load_n(&enabled,__ATOMIC_ACQUIRE);
 if(v<0){const char*e=getenv("SE64_SLEEP0_BACKOFF");v=e&&e[0]=='1'&&!e[1];__atomic_store_n(&enabled,v,__ATOMIC_RELEASE);}
 return se64_livectl_switch_read64(&se64_livectl_sleep0_backoff64,v); /* livectl64.h live override */
}
typedef struct{uint64_t last_ns;unsigned run;}SeSleep0State64;
static inline unsigned se_sleep0_nap_us64(SeSleep0State64*s,uint64_t now_ns){
 if(s->last_ns&&now_ns>=s->last_ns&&now_ns-s->last_ns<UINT64_C(1000000)){if(s->run<UINT_MAX)++s->run;}else s->run=0;
 s->last_ns=now_ns;
 if(s->run<16)return 0;
 unsigned shift=(s->run-16)/8;if(shift>6)shift=6; /* 20,40,..,1280 -> cap 1000 */
 unsigned us=20u<<shift;return us>1000u?1000u:us;
}
static __thread SeSleep0State64 se_sleep0_state64;
static inline unsigned se_sleep0_nap_begin64(void){
 if(!se_sleep0_backoff_enabled64())return 0;
 uint64_t now=se_sleep0_now_ns64();unsigned us=se_sleep0_nap_us64(&se_sleep0_state64,now);
 /* a nap re-bases last_ns when it ends (se_sleep0_nap64) */
 return us;
}
static inline void se_sleep0_nap64(unsigned us){
 struct timespec ts={0,(long)us*1000L};while(nanosleep(&ts,&ts)&&errno==EINTR){}
 se_sleep0_state64.last_ns=se_sleep0_now_ns64(); /* nap time is not guest work between two polls */
}
/* Opt-in (SE64_STT_BACKOFF=1): SwitchToThread runs use the same poll-backoff
 * schedule as SE64_SLEEP0_BACKOFF (20 us doubling every 8 polls after 16
 * consecutive no-success calls, cap 1 ms). A SwitchToThread that observed
 * another guest CPU run (returned TRUE) made progress, so its run resets; a
 * no-success call keeps counting. Separate per-thread state from Sleep(0):
 * the two imports have different progress signals and need not couple their
 * counters. Same contract as Sleep(0): no guest register/flag/memory effect,
 * and the default (off) path is exactly today's FIFO yield. */
static inline int se_stt_backoff_enabled64(void){
 static int enabled=-1;int v=__atomic_load_n(&enabled,__ATOMIC_ACQUIRE);
 if(v<0){const char*e=getenv("SE64_STT_BACKOFF");v=e&&e[0]=='1'&&!e[1];__atomic_store_n(&enabled,v,__ATOMIC_RELEASE);}
 return se64_livectl_switch_read64(&se64_livectl_stt_backoff64,v); /* livectl64.h live override */
}
static __thread SeSleep0State64 se_stt_state64;
static inline unsigned se_stt_nap_begin64(void){
 if(!se_stt_backoff_enabled64())return 0;
 uint64_t now=se_sleep0_now_ns64();unsigned us=se_sleep0_nap_us64(&se_stt_state64,now);
 return us; /* the actual nap re-bases last_ns when it ends (se_stt_nap64) */
}
static inline void se_stt_nap64(unsigned us){
 struct timespec ts={0,(long)us*1000L};while(nanosleep(&ts,&ts)&&errno==EINTR){}
 se_stt_state64.last_ns=se_sleep0_now_ns64(); /* nap time is not guest work between two polls */
}
/* SwitchToThread has a progress signal Sleep(0) lacks: the TRUE/FALSE result.
 * The caller reports it right after the yield returns; a success resets the
 * consecutive-run counter so a productive assist loop never starts napping. */
static inline void se_stt_note64(int ran_another_cpu){
 if(ran_another_cpu){se_stt_state64.run=0;se_stt_state64.last_ns=0;}
}
/* Wait without returning to guest code yet. SleepEx uses the same wait, then
 * checks its completion profile and returns its DWORD status separately. */
static inline int se_execution_sleep_wait64(SeCpu*c,SeExecutionTurn*turn,const SeTimeScale64*scale){
 /* Wider guest lanes may perform ordinary Sleep(0) without draining every
  * other lane twice. No provider registry or borrowed guest pointer is used.
  * The embedding must explicitly admit this route; every other sleep keeps
  * the exclusive provider protocol below. */
 /* Opt-in (SE64_LANE_IMPORTS=1): a finite Sleep(ms>0) touches no shared native
  * state either, so the lane leaves the epoch for the nap instead of taking the
  * exclusive provider turn twice (leave+enter = two stop-the-world drains). */
 if(turn&&se_execution_lane_imports_enabled64()&&se_execution_parallel_all64(turn)&&turn->parallel&&!turn->held&&turn->epoch_active&&!turn->import_depth&&!c->error&&(uint32_t)se_winarg(c,0)!=0&&(uint32_t)se_winarg(c,0)!=UINT32_MAX){
  uint32_t ms=se_time_scale_timeout_dword64(scale,(uint32_t)se_winarg(c,0));
  if(ms&&ms!=UINT32_MAX){
   if(!se_ptr(c,c->r[4],8,0))return c->error;
   se_execution_epoch_pause64(turn);
   struct timespec remaining={(time_t)(ms/1000),(long)(ms%1000)*1000000};int rc=0;
   while(nanosleep(&remaining,&remaining))if(errno!=EINTR){rc=-1;break;}
   se_execution_epoch_resume64(turn);
   if(rc)return c->error=SE_TARGET;
   return SE_OK;
  }
 }
 if(turn&&se_execution_parallel_all64(turn)&&turn->parallel&&!turn->held&&turn->epoch_active&&!turn->import_depth&&!c->error&&(uint32_t)se_winarg(c,0)==0){
  if(!se_ptr(c,c->r[4],8,0))return c->error;
  se_execution_epoch_pause64(turn);
  {unsigned nap=se_sleep0_nap_begin64();if(nap)se_sleep0_nap64(nap);else sched_yield();}
  se_execution_epoch_resume64(turn);
  return SE_OK;
 }
 if(!turn||!turn->held||!turn->process)return c->error=SE_TARGET;
 uint32_t ms=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(ms==UINT32_MAX)return c->error=SE_TARGET;
 ms=se_time_scale_timeout_dword64(scale,ms);
 /* Validate the return stack before a native scheduling side effect. */
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(!ms){
  unsigned nap=se_sleep0_nap_begin64();
  if(nap){ /* opt-in poll backoff: nap with the turn released */
   if(se_execution_leave(turn))return c->error=SE_TARGET;
   se_sleep0_nap64(nap);
   if(se_execution_enter(turn))return c->error=SE_TARGET;
   se_execution_refresh(c,turn);
   return SE_OK;
  }
  if(se_execution_yield_cpu(c,turn))return c->error=SE_TARGET;
  return SE_OK; /* Zero duration yields through FIFO turn admission. */
 }
 if(se_execution_leave(turn))return c->error=SE_TARGET;
 int rc=0;
 struct timespec remaining={(time_t)(ms/1000),(long)(ms%1000)*1000000};
 while(nanosleep(&remaining,&remaining))if(errno!=EINTR){rc=-1;break;}
 if(se_execution_enter(turn))return c->error=SE_TARGET;
 se_execution_refresh(c,turn);
 if(rc)return c->error=SE_TARGET;
 return SE_OK;
}
static inline int se_execution_sleep_import_scaled(SeCpu*c,SeExecutionTurn*turn,const SeTimeScale64*scale){
 uint64_t result=c->r[0];
 if(se_execution_sleep_wait64(c,turn,scale))return c->error;
 return se_crt_return(c,result); /* VOID: no invented RAX return value. */
}
static inline int se_execution_sleep_import(SeCpu*c,SeExecutionTurn*turn){
 return se_execution_sleep_import_scaled(c,turn,(const SeTimeScale64*)0);
}
#endif
