/* Opt-in (SE64_LANE_STATS=1) accounting of provider imports by thunk: how often
 * each one is served by a lane vs. takes the exclusive epoch, and the wall
 * time spent acquiring (draining every lane) and holding the exclusive turn.
 * Diagnostic only: no guest state is read or written. A line block is printed
 * to stderr by whichever thread passes the 60 s deadline first. */
#ifndef SE64_LANE_STATS64_H
#define SE64_LANE_STATS64_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "livectl_switch64.h"
#define SE_LANE_STATS_BASE64 UINT64_C(0x7001000000)
#define SE_LANE_STATS_SLOTS64 0x400u
#define SE_LANE_WHY_MAX64 12u
#define SE_LANE_XSLOTS64 4096u
/* why[k]: exclusive calls whose guest-v1 "hot" admission was refused for reason k (see HOT_GUARD in parallel_hot64.py). */
typedef struct{uint64_t lane,excl,wait_ns,hold_ns,why[SE_LANE_WHY_MAX64];}SeLaneStat64;
static SeLaneStat64 se_lane_stat64[SE_LANE_STATS_SLOTS64];
/* Every other target (guest code 0x14..., D3D11/DXGI/XAudio/input thunks, ...): open-addressed table keyed by target. */
static uint64_t se_lane_xkey64[SE_LANE_XSLOTS64];
static SeLaneStat64 se_lane_xstat64[SE_LANE_XSLOTS64];
static uint64_t se_lane_xlost64;
/* Reason the last child_parallel_hot64 call on this thread refused the hot (no-exclusive) path; 0 = none/unknown. */
static _Thread_local unsigned se_hot_why64;
static uint64_t se_lane_stats_next64;
/* Time with epoch_writer set (every lane parked or draining), summed. The
 * begin/end calls run under epoch_gate, so a plain pair of globals is safe. */
static uint64_t se_lane_stats_writer_t0,se_lane_stats_writer_ns,se_lane_stats_writer_n,se_lane_stats_t_first;
static inline int se_lane_stats_enabled64(void){
 static int enabled=-1;int v=__atomic_load_n(&enabled,__ATOMIC_ACQUIRE);
 if(v<0){const char*e=getenv("SE64_LANE_STATS");v=e&&e[0]=='1'&&!e[1];__atomic_store_n(&enabled,v,__ATOMIC_RELEASE);}
 return se64_livectl_switch_read64(&se64_livectl_lane_stats64,v); /* livectl64.h live override */
}
static inline uint64_t se_lane_stats_now64(void){struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);return (uint64_t)ts.tv_sec*UINT64_C(1000000000)+(uint64_t)ts.tv_nsec;}
static inline SeLaneStat64*se_lane_stats_slot64(uint64_t target){
 if(target>=SE_LANE_STATS_BASE64){uint64_t i=(target-SE_LANE_STATS_BASE64)>>4;if(i<SE_LANE_STATS_SLOTS64)return &se_lane_stat64[i];}
 uint64_t h=(target*UINT64_C(0x9e3779b97f4a7c15))>>52; /* 12 bits */
 for(unsigned k=0;k<64;k++){
  uint64_t*key=&se_lane_xkey64[(h+k)&(SE_LANE_XSLOTS64-1)];uint64_t cur=__atomic_load_n(key,__ATOMIC_ACQUIRE);
  if(cur==target+1)return &se_lane_xstat64[(h+k)&(SE_LANE_XSLOTS64-1)];
  if(!cur){uint64_t want=0;if(__atomic_compare_exchange_n(key,&want,target+1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)||want==target+1)return &se_lane_xstat64[(h+k)&(SE_LANE_XSLOTS64-1)];}
 }
 __atomic_fetch_add(&se_lane_xlost64,1,__ATOMIC_RELAXED);return NULL;
}
static inline void se_lane_stats_writer_begin64(void){uint64_t n=se_lane_stats_now64();se_lane_stats_writer_t0=n;if(!se_lane_stats_t_first)se_lane_stats_t_first=n;}
static inline void se_lane_stats_writer_end64(void){if(se_lane_stats_writer_t0){se_lane_stats_writer_ns+=se_lane_stats_now64()-se_lane_stats_writer_t0;++se_lane_stats_writer_n;se_lane_stats_writer_t0=0;}}
static inline void se_lane_stats_lane64(uint64_t target){
 SeLaneStat64*s=se_lane_stats_slot64(target);if(s)__atomic_fetch_add(&s->lane,1,__ATOMIC_RELAXED);
}
static inline void se_lane_stats_dump64(int final){
 static SeLaneStat64*ptr[SE_LANE_STATS_SLOTS64+SE_LANE_XSLOTS64];static uint64_t tgt[SE_LANE_STATS_SLOTS64+SE_LANE_XSLOTS64];
 unsigned n=0;uint64_t class_excl[8]={0},class_ms[8]={0},class_lane[8]={0};
 for(unsigned i=0;i<SE_LANE_STATS_SLOTS64;i++)if(se_lane_stat64[i].lane||se_lane_stat64[i].excl){ptr[n]=&se_lane_stat64[i];tgt[n++]=SE_LANE_STATS_BASE64+((uint64_t)i<<4);}
 for(unsigned i=0;i<SE_LANE_XSLOTS64;i++){uint64_t k=__atomic_load_n(&se_lane_xkey64[i],__ATOMIC_ACQUIRE);if(k&&(se_lane_xstat64[i].lane||se_lane_xstat64[i].excl)){ptr[n]=&se_lane_xstat64[i];tgt[n++]=k-1;}}
 for(unsigned a=0;a<n;a++){
  uint64_t t=tgt[a];unsigned cl=t<UINT64_C(0x7000000000)?0:t<UINT64_C(0x7001000000)?1:t<UINT64_C(0x7001004000)?2:t<UINT64_C(0x7005000000)?3:t<UINT64_C(0x7006000000)?4:t<UINT64_C(0x7009000000)?5:6;
  class_excl[cl]+=__atomic_load_n(&ptr[a]->excl,__ATOMIC_RELAXED);class_lane[cl]+=__atomic_load_n(&ptr[a]->lane,__ATOMIC_RELAXED);
  class_ms[cl]+=(__atomic_load_n(&ptr[a]->hold_ns,__ATOMIC_RELAXED)+__atomic_load_n(&ptr[a]->wait_ns,__ATOMIC_RELAXED))/1000000;}
 for(unsigned a=0;a<n;a++)for(unsigned b=a+1;b<n;b++){
  uint64_t ka=__atomic_load_n(&ptr[a]->hold_ns,__ATOMIC_RELAXED)+__atomic_load_n(&ptr[a]->wait_ns,__ATOMIC_RELAXED);
  uint64_t kb=__atomic_load_n(&ptr[b]->hold_ns,__ATOMIC_RELAXED)+__atomic_load_n(&ptr[b]->wait_ns,__ATOMIC_RELAXED);
  if(kb>ka){SeLaneStat64*p=ptr[a];ptr[a]=ptr[b];ptr[b]=p;uint64_t t=tgt[a];tgt[a]=tgt[b];tgt[b]=t;}}
 uint64_t now=se_lane_stats_now64();
 fprintf(stderr,"lane_stats64 mono_s=%llu final=%d imports=%u writer_epochs=%llu writer_ms=%llu since_first_ms=%llu xlost=%llu\n",(unsigned long long)(now/UINT64_C(1000000000)),final,n,
  (unsigned long long)se_lane_stats_writer_n,(unsigned long long)(se_lane_stats_writer_ns/1000000),(unsigned long long)(se_lane_stats_t_first?(now-se_lane_stats_t_first)/1000000:0),(unsigned long long)se_lane_xlost64);
 static const char*const names[7]={"guest","other7000","prov7001","gap7001-7005","d3d11_7005","dxgi_input_xaudio_7006-9","rest_700a+"};
 for(unsigned c=0;c<7;c++)fprintf(stderr,"lane_stats64 class=%s lane=%llu excl=%llu cost_ms=%llu\n",names[c],(unsigned long long)class_lane[c],(unsigned long long)class_excl[c],(unsigned long long)class_ms[c]);
 /* after the 24 most expensive targets, also list the 8 most frequent of the rest */
 for(unsigned a=24;a<n;a++)for(unsigned b=a+1;b<n;b++){
  uint64_t ka=ptr[a]->lane+ptr[a]->excl,kb=ptr[b]->lane+ptr[b]->excl;
  if(kb>ka){SeLaneStat64*p=ptr[a];ptr[a]=ptr[b];ptr[b]=p;uint64_t t=tgt[a];tgt[a]=tgt[b];tgt[b]=t;}}
 for(unsigned k=0;k<n&&k<32;k++){SeLaneStat64*s=ptr[k];
  fprintf(stderr,"lane_stats64 thunk=0x%llx obj=%lld slot=%lld lane=%llu excl=%llu wait_ms=%llu hold_ms=%llu why=",(unsigned long long)tgt[k],
   (long long)((tgt[k]>=UINT64_C(0x7005000000)&&tgt[k]<UINT64_C(0x7006000000))?(long long)((tgt[k]-UINT64_C(0x7005000000))>>12):-1),(long long)((tgt[k]>=UINT64_C(0x7005000000)&&tgt[k]<UINT64_C(0x7006000000))?(long long)((tgt[k]&0xfff)>>4):-1),
   (unsigned long long)__atomic_load_n(&s->lane,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&s->excl,__ATOMIC_RELAXED),
   (unsigned long long)(__atomic_load_n(&s->wait_ns,__ATOMIC_RELAXED)/1000000),(unsigned long long)(__atomic_load_n(&s->hold_ns,__ATOMIC_RELAXED)/1000000));
  for(unsigned w=0;w<SE_LANE_WHY_MAX64;w++)fprintf(stderr,"%s%llu",w?",":"",(unsigned long long)__atomic_load_n(&s->why[w],__ATOMIC_RELAXED));
  fputc('\n',stderr);}
}
static inline void se_lane_stats_tick64(void){
 uint64_t now=se_lane_stats_now64(),next=__atomic_load_n(&se_lane_stats_next64,__ATOMIC_RELAXED);
 if(now<next)return;
 if(!next){__atomic_compare_exchange_n(&se_lane_stats_next64,&next,now+UINT64_C(60000000000),0,__ATOMIC_RELAXED,__ATOMIC_RELAXED);return;}
 if(__atomic_compare_exchange_n(&se_lane_stats_next64,&next,now+UINT64_C(60000000000),0,__ATOMIC_RELAXED,__ATOMIC_RELAXED))se_lane_stats_dump64(0);
}
/* exclusive-section bookkeeping: begin returns the start stamp, end adds waits. */
static inline void se_lane_stats_excl64(uint64_t target,uint64_t t0,uint64_t t_entered,uint64_t t_left){
 SeLaneStat64*s=se_lane_stats_slot64(target);if(!s)return;
 __atomic_fetch_add(&s->excl,1,__ATOMIC_RELAXED);
 {unsigned w=se_hot_why64;if(w>=SE_LANE_WHY_MAX64)w=SE_LANE_WHY_MAX64-1;__atomic_fetch_add(&s->why[w],1,__ATOMIC_RELAXED);}
 __atomic_fetch_add(&s->wait_ns,t_entered-t0,__ATOMIC_RELAXED);
 __atomic_fetch_add(&s->hold_ns,t_left-t_entered,__ATOMIC_RELAXED);
 se_lane_stats_tick64();
}
#endif
