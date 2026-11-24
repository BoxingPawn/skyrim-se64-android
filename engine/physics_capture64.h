/* Bounded, default-off private capture of genuine instruction-boundary states.
 * Observes through cloned SeCpu readers only; never repairs guest state.
 * Partial page closure is explicit: replay must reject uncaptured dependencies.
 */
#ifndef SE64_PHYSICS_CAPTURE64_H
#define SE64_PHYSICS_CAPTURE64_H
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <time.h>
#include "physics_capture_targets64.h"
enum { SE_PHYSICS_CAPTURE_PAGES64=512, SE_PHYSICS_CAPTURE_SAMPLES64=16 };
typedef struct {uint64_t r[16];uint8_t xmm[16][16];uint64_t rip,flags;uint32_t mxcsr,code;} SePhysicsState64;
typedef struct {uint64_t address;uint8_t pre[4096];} SePhysicsPage64;
typedef struct {
 SeCpu *cpu;int (*prior)(SeCpu*);uint64_t seen[SE_PHYSICS_CAPTURE_TARGETS64];
 SePhysicsState64 pre;uint64_t ret,rsp,serial,entry_steps;unsigned used,point,active;uint64_t last[16];
 SePhysicsPage64 *pages;FILE *stream;
} SePhysicsCapture64;
static _Thread_local SePhysicsCapture64 se_physics_capture_state64;
static inline void se_physics_capture_pack64(SePhysicsState64*s,const SeCpu*c){
 memcpy(s->r,c->r,128);memcpy(s->xmm,c->xmm,256);s->rip=c->rip;s->flags=c->flags;s->mxcsr=c->mxcsr;s->code=c->error;
}
/* Opt-in diagnostic (SE64_PHYSICS_CAPTURE=1). The flag is cached once per
 * process: `se_physics_capture_begin64` runs on EVERY routed import in the
 * play profile, and a per-dispatch getenv() was measured as a real cost there
 * (round21 se64-ds-rtdiet2). Default (unset) = one relaxed load + test, no
 * getenv, no allocation, no guest state and no memory access: the whole
 * capture pipeline is unreachable until the operator asks for it. */
static inline int se_physics_capture_enabled64(void){
 static int enabled=-1;
 int v=__atomic_load_n(&enabled,__ATOMIC_RELAXED);
 if(v<0){const char*e=getenv("SE64_PHYSICS_CAPTURE");
  v=e&&e[0]=='1'&&!e[1];
  __atomic_store_n(&enabled,v,__ATOMIC_RELAXED);
  v=__atomic_load_n(&enabled,__ATOMIC_RELAXED);}
 return v;
}
/* Preserve first read of a page; no allocation/reallocation after admission. */
static inline void se_physics_capture_page64(const SeCpu*c,SePhysicsCapture64*s,uint64_t a){
 a&=~UINT64_C(4095);if(a<4096||a>UINT64_MAX-4095)return;
 for(unsigned i=0;i<s->used;++i)if(s->pages[i].address==a)return;
 if(s->used==SE_PHYSICS_CAPTURE_PAGES64)return;
 SeCpu copy=*c;copy.error=0;const uint8_t*p=se_ptr(&copy,a,4096,0);if(!p||copy.error)return;
 SePhysicsPage64*q=&s->pages[s->used++];q->address=a;memcpy(q->pre,p,4096);
}
static inline void se_physics_capture_around64(const SeCpu*c,SePhysicsCapture64*s,uint64_t a){
 if(a>=4096)se_physics_capture_page64(c,s,a-4096);
 se_physics_capture_page64(c,s,a);
 if(a<=UINT64_MAX-4096)se_physics_capture_page64(c,s,a+4096);
}
static inline void se_physics_capture_start64(const SeCpu*c,SePhysicsCapture64*s,unsigned point){
 SeCpu peek=*c;peek.error=0;uint64_t ret=se_load(&peek,c->r[4],8);if(peek.error)return;
 /* A data/caller snapshot is not an allocation or imported-call oracle. */
 if(!s->pages)s->pages=calloc(SE_PHYSICS_CAPTURE_PAGES64,sizeof *s->pages);
 if(!s->pages)return;
 if(!s->stream){char path[96];int ok=0;uint64_t tid=0;
  if(c->gs_base<=UINT64_MAX-0x48){peek=*c;peek.error=0;tid=se_load(&peek,c->gs_base+0x48,8);ok=!peek.error;}
  if(!ok)return;snprintf(path,sizeof path,"physics-capture-%llx.bin",(unsigned long long)tid);
  s->stream=fopen(path,"wbx");if(!s->stream)return;
 }
 s->used=0;s->ret=ret;s->rsp=c->r[4];s->point=point;s->entry_steps=c->steps;
 se_physics_capture_pack64(&s->pre,c);
 for(unsigned i=0;i<16;++i)se_physics_capture_around64(c,s,c->r[i]);
 se_physics_capture_around64(c,s,c->gs_base);se_physics_capture_around64(c,s,c->r[4]-8192);
 /* Implicit-TLS closure (tether method 0x1403f0f90 -> 0x140ea6f10 reads the TLS index
  * 0x1435f1a58, then gs:[0x58][index]+0x9e8). Capture the vector page and, for the first
  * eight vector slots, the TLS data page plus the page holding +0x9e8. Bounded; the
  * TEB/vector/data layout itself is not assumed. */
 if(c->gs_base<=UINT64_MAX-0x58){SeCpu pk=*c;pk.error=0;uint64_t vec=se_load(&pk,c->gs_base+0x58,8);
  if(!pk.error&&vec){se_physics_capture_page64(c,s,vec);
   for(unsigned i=0;i<8;++i){pk=*c;pk.error=0;uint64_t d=se_load(&pk,vec+(uint64_t)i*8,8);
    if(!pk.error&&d&&d<=UINT64_MAX-0x1000){se_physics_capture_page64(c,s,d);se_physics_capture_page64(c,s,d+0x9e8);}}}}
 /* Captured live timestep/settings pages, not PE initial values. The two added
  * pages hold the genuine frame-delta operand 0x14202a508 and the tether-chain
  * data slot 0x1435f1a58 observed as genuine replay dependencies on 2026-11-07. */
 se_physics_capture_page64(c,s,UINT64_C(0x14202d000));se_physics_capture_page64(c,s,UINT64_C(0x14328e000));
 se_physics_capture_page64(c,s,UINT64_C(0x14202a000));se_physics_capture_page64(c,s,UINT64_C(0x1435f1000));
 /* One pointer edge from the first 512B of the four Win64 arguments.
  * No claim of a complete object/solver transitive closure. */
 static const unsigned args[]={1,2,8,9};
 uint64_t first_edge[128];unsigned first_edge_count=0;
 for(unsigned k=0;k<4;++k)for(unsigned off=0;off<512;off+=8){uint64_t a=c->r[args[k]];
  if(a>UINT64_MAX-off)continue;peek=*c;peek.error=0;uint64_t p=se_load(&peek,a+off,8);
  if(!peek.error)se_physics_capture_page64(c,s,p);
  if(!peek.error&&p&&first_edge_count<128&&p<=UINT64_MAX-64)first_edge[first_edge_count++]=p;
 }
 /* Bounded second pointer edge, only for the character-controller points whose
  * genuine 2026-11-07 rows faulted at first-alert heap objects (0xa03../0xa04..);
  * first 64B of each first-edge object, same bounded page budget. */
 if(point==31||point==32){for(unsigned i=0;i<first_edge_count;++i){uint64_t p=first_edge[i];
  for(unsigned off=0;off<64;off+=8){peek=*c;peek.error=0;uint64_t q=se_load(&peek,p+off,8);
   if(!peek.error)se_physics_capture_page64(c,s,q);}}}
 /* Whole-page pointer expansion for the tether receiver (30) and controller points (31/32):
  * genuine rows faulted at heap objects reached from fields beyond the first 512B of an
  * argument object (e.g. receiver+0xb10). Scan the complete page of each argument for
  * qwords that are readable non-image addresses and capture their pages. Separate bounded
  * budget (48 new pages); no object layout is assumed, nothing is repaired. */
 if(point>=30&&point<=32){unsigned base_used=s->used;
  for(unsigned k=0;k<4;++k){uint64_t a=c->r[args[k]]&~UINT64_C(4095);if(a<4096||a>UINT64_MAX-4095)continue;
   SeCpu pk=*c;pk.error=0;const uint8_t*pg=se_ptr(&pk,a,4096,0);if(!pg||pk.error)continue;
   uint8_t snap[4096];memcpy(snap,pg,4096);
   for(unsigned off=0;off<4096&&s->used-base_used<48;off+=8){uint64_t q;memcpy(&q,snap+off,8);
    if(q<UINT64_C(0x10000)||(q>=UINT64_C(0x140000000)&&q<UINT64_C(0x150000000)))continue;
    se_physics_capture_page64(c,s,q);}}
  /* Second level: scan the pages added by the first level (controller chain
   * rcx+0x350 -> object -> [+0x10] -> [+0x430] is deeper than one hop). Budget 96 pages. */
  unsigned lvl1_end=s->used,lvl2_base=s->used;
  for(unsigned i=base_used;i<lvl1_end;++i){
   for(unsigned off=0;off<4096&&s->used-lvl2_base<96;off+=8){uint64_t q;memcpy(&q,s->pages[i].pre+off,8);
    if(q<UINT64_C(0x10000)||(q>=UINT64_C(0x140000000)&&q<UINT64_C(0x150000000)))continue;
    se_physics_capture_page64(c,s,q);}}}
 memcpy(s->last,c->r,sizeof s->last);
 s->active=1;++s->serial;
}
static inline void se_physics_capture_finish64(const SeCpu*c,SePhysicsCapture64*s){
 SePhysicsState64 post;se_physics_capture_pack64(&post,c);struct timespec ts={0};clock_gettime(CLOCK_MONOTONIC,&ts);
 uint64_t h[]={UINT64_C(0x5345504859533031),s->serial,s->point,s->used,s->entry_steps,c->steps,(uint64_t)ts.tv_sec,(uint64_t)ts.tv_nsec,c->defined_flags,c->gs_base};
 int good=fwrite(h,1,sizeof h,s->stream)==sizeof h&&fwrite(&s->pre,1,sizeof s->pre,s->stream)==sizeof s->pre&&fwrite(&post,1,sizeof post,s->stream)==sizeof post;
 for(unsigned i=0;i<s->used&&good;++i){SePhysicsPage64*p=&s->pages[i];SeCpu copy=*c;copy.error=0;const uint8_t*after=se_ptr(&copy,p->address,4096,0);uint64_t readable=after&&!copy.error;
  good=fwrite(&p->address,1,8,s->stream)==8&&fwrite(&readable,1,8,s->stream)==8&&fwrite(p->pre,1,4096,s->stream)==4096;
  if(good&&readable)good=fwrite(after,1,4096,s->stream)==4096;
 }
 fflush(s->stream);s->active=0;
 if(!good){fclose(s->stream);s->stream=NULL;/* no guest error */}
}
/* On-demand page discovery while a tether/controller call is active (points 30-32):
 * the safepoint runs before each instruction, so any register that newly points into a
 * different page has that page (and the next one, for object spans) snapshotted before the
 * instruction using it executes. Pages first touched by an earlier write through an address
 * not held in a register can only be seen post-write; the replay's live-post comparison
 * flags such rows. Pure observation: no guest state or memory is altered. */
static inline void se_physics_capture_scan64(const SeCpu*c,SePhysicsCapture64*s){
 for(unsigned i=0;i<16;++i){uint64_t v=c->r[i],o=s->last[i];if((v>>12)==(o>>12))continue;s->last[i]=v;
  if(v<UINT64_C(0x10000)||(v>=UINT64_C(0x140000000)&&v<UINT64_C(0x150000000)))continue;
  se_physics_capture_page64(c,s,v);if(v<=UINT64_MAX-4096)se_physics_capture_page64(c,s,v+4096);}
}
static inline void se_physics_capture_observe64(SeCpu*c,SePhysicsCapture64*s){
 if(s->active){
  if(c->rip==s->ret&&s->rsp<=UINT64_MAX-8&&c->r[4]==s->rsp+8)se_physics_capture_finish64(c,s);
  else if(c->steps-s->entry_steps>UINT64_C(2000000))s->active=0;
  else{if(s->point>=30&&s->point<=32)se_physics_capture_scan64(c,s);return;}
 }
 int point=se_physics_capture_target64(c->rip);if(!point)return;
 uint64_t*n=&s->seen[point-1];if(*n==UINT64_MAX)return;++*n;
 /* Bounded sampling continues through a long original cart ride. */
 if(*n<=SE_PHYSICS_CAPTURE_SAMPLES64||(!(*n&(*n-1))&&*n<UINT64_C(1)<<24))se_physics_capture_start64(c,s,(unsigned)point);
}
static int se_physics_capture_step64(SeCpu*c){
 int saved_errno=errno;SePhysicsCapture64*s=&se_physics_capture_state64;
 if(s->cpu==c)se_physics_capture_observe64(c,s);
 errno=saved_errno;return s->prior?s->prior(c):SE_OK;
}
typedef struct {int active;int (*prior)(SeCpu*);} SePhysicsCaptureScope64;
static inline void se_physics_capture_begin64(SeCpu*c,SePhysicsCaptureScope64*scope){
 scope->active=0;if(!c||!se_physics_capture_enabled64()||c->safepoint==se_physics_capture_step64)return;
 SePhysicsCapture64*s=&se_physics_capture_state64;
 if(s->cpu!=c){s->active=0;s->cpu=c;}
 scope->prior=c->safepoint;s->prior=c->safepoint;c->safepoint=se_physics_capture_step64;scope->active=1;
}
static inline void se_physics_capture_end64(SeCpu*c,SePhysicsCaptureScope64*scope){
 if(!scope->active)return;int saved_errno=errno;SePhysicsCapture64*s=&se_physics_capture_state64;
 if(s->active&&c->rip==s->ret&&c->r[4]==s->rsp+8)se_physics_capture_finish64(c,s);
 if(c->error)s->active=0;
 if(c->safepoint==se_physics_capture_step64)c->safepoint=scope->prior;
 errno=saved_errno;
}
#endif
