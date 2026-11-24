/* Opt-in post-prefix switch: serve functions of the immutable prefix AOT from the
 * whole-image bundle after the strict prefix has been serialized.
 *
 * The caller (the generated driver dispatch, see postprefix_swap_driver64.py) only
 * calls se_postswap_try64() when child_dispatch_armed && child_after_strict_prefix, so
 * the strict prefix bytes can never be affected: the switch is a pure dispatch decision
 * taken strictly after serialization.
 *
 * Identity: the generated table lists exactly the roots whose canonical lift
 * (relift of the immutable cache CFG, multi_entry=True) hashes to the source_sha256 the
 * bundle recorded. The runtime re-checks, per root and once at initialization, that
 *   - the bundle's runtime SHA equals the driver's runtime pin (the bundle id is NOT a
 *     pin: HOST x86 and Android ARM64 bundles of the same canonical lifts differ in id),
 *   - the root record exists, its target is the root and its image is pinned,
 *   - record->source_sha256 equals the planned canonical hash,
 *   - the ABI manifest of the record is valid for exactly that target/image/runtime/source.
 * Any root failing a check is refused (it keeps the static / refreshed route); a failed
 * bundle runtime check refuses every root. No guest state is touched when a root is
 * not served: the function returns 0 and the caller continues with the unchanged switch.
 *
 * Live frames: a function already executing in the prefix AOT keeps running there; all
 * transfers into a function go through dispatch (se_call_static/se_tail_static forward to
 * c->dispatch in the immutable objects), and returns use the guest stack, so a frame is
 * never migrated. Both routes implement the same guest ABI (rip=target on entry, status
 * return, tail-pending protocol) and the default-case bundle route already serves
 * non-prefix targets to prefix callers through the very same invocation. */
#ifndef SE64_POSTPREFIX_SWAP64_H
#define SE64_POSTPREFIX_SWAP64_H
#include "body_bundle64.h"
#include <stdatomic.h>

/* Same invocation as the default bundle route of the tree this header is built into
 * (older trees call the entry directly; the parallel-dispatch trees use the owner dispatcher). */
#ifndef SE_POSTSWAP_INVOKE64
#define SE_POSTSWAP_INVOKE64(c,entry) se_body_guest_invoke64(c,entry)
#endif
#ifndef SE64_POSTPREFIX_SWAP_DEFAULT
#define SE64_POSTPREFIX_SWAP_DEFAULT 0
#endif
#define SE_POSTSWAP_SLOTS64 65536u
typedef struct {
 _Atomic(uint64_t) root;        /* 0 = empty */
 SeBodyEntry64 entry;           /* published before root (release) */
} SePostSwapSlot64;
typedef struct {
 _Atomic int state;             /* 0 uninitialised, 1 initialising, 2 ready, 3 disabled */
 unsigned accepted, refused, bundle_refused;
 uint64_t lo, hi;               /* accepted root range: cheap reject before the hash lookup */
 SePostSwapSlot64 slots[SE_POSTSWAP_SLOTS64];
} SePostSwap64;

/* One state/handle per translation unit (the generated driver); contracts may preset them. */
static SePostSwap64 se_postswap_state64;
static SeBodyBundleHandle64 se_postswap_handle64;

static inline size_t se_postswap_hash64(uint64_t root){
 return (size_t)((root*UINT64_C(0x9e3779b97f4a7c15))>>40)&(SE_POSTSWAP_SLOTS64-1u);
}
/* Optional run-time override for same-process A/B measurements and contracts: <0 = none,
 * 0/1 = force. Only a control thread of a measurement driver ever writes it. */
static int se_postswap_ctl64=-1;
/* Mode: HOST env SE64_POSTPREFIX_SWAP=1 (0 forces off), otherwise the compile-time default. */
static inline int se_postswap_mode64(void){
 static int mode=-1;
 int ctl=__atomic_load_n(&se_postswap_ctl64,__ATOMIC_RELAXED);
 if(ctl>=0)return ctl;
 int m=__atomic_load_n(&mode,__ATOMIC_RELAXED);
 if(m>=0)return m;
 m=SE64_POSTPREFIX_SWAP_DEFAULT;
#if !defined(__ANDROID__)
 {const char*v=getenv("SE64_POSTPREFIX_SWAP");if(v&&(!strcmp(v,"1")||!strcmp(v,"0")))m=v[0]=='1';}
#endif
 __atomic_store_n(&mode,m,__ATOMIC_RELAXED);return m;
}
static inline void se_postswap_publish64(SePostSwap64*s,uint64_t root,SeBodyEntry64 entry){
 size_t h=se_postswap_hash64(root);
 while(atomic_load_explicit(&s->slots[h].root,memory_order_relaxed))h=(h+1)&(SE_POSTSWAP_SLOTS64-1u);
 s->slots[h].entry=entry;
 atomic_store_explicit(&s->slots[h].root,root,memory_order_release);
}
/* Generic initialisation over an explicit table (the generated header supplies one). */
typedef struct {uint64_t root;const char sha[65];} SePostSwapRow64;
static inline void se_postswap_init_locked64(SePostSwap64*s,SeBodyBundleHandle64*h,const char*runtime,
                                             const SePostSwapRow64*rows,size_t count){
 s->accepted=s->refused=s->bundle_refused=0;s->lo=s->hi=0;
 if(count>SE_POSTSWAP_SLOTS64/2||se_body_bundle_load64(h)||!h->find||!h->runtime||
    strcmp(h->runtime(),runtime)){
  s->bundle_refused=1;s->refused=(unsigned)count;
  fprintf(stderr,"postprefix_swap64 disabled runtime_pin_mismatch=1 roots=%zu\n",count);return;
 }
 for(size_t i=0;i<count;++i){
  const SeBodyBundleRecord64*r=h->find(rows[i].root);
  const SeBodyAbi64*a=r&&r->abi?r->abi():NULL;
  if(!r||!r->entry||!a||r->target!=rows[i].root||!r->image_sha256||!r->source_sha256||
     !se_body_bundle_image_pinned64(r->image_sha256)||strcmp(r->source_sha256,rows[i].sha)||
     !se_body_bundle_manifest_ok64(a,r->target,r->image_sha256,runtime,r->source_sha256)){
   ++s->refused;continue;
  }
  se_postswap_publish64(s,rows[i].root,r->entry);++s->accepted;
  if(!s->lo||rows[i].root<s->lo)s->lo=rows[i].root;
  if(rows[i].root>s->hi)s->hi=rows[i].root;
 }
 fprintf(stderr,"postprefix_swap64 ready accepted=%u refused=%u\n",s->accepted,s->refused);
}
static inline int se_postswap_ready64(SePostSwap64*s,SeBodyBundleHandle64*h,const char*runtime,
                                      const SePostSwapRow64*rows,size_t count){
 int st=atomic_load_explicit(&s->state,memory_order_acquire);
 if(st==2)return 1;if(st==3)return 0;
 for(;;){
  int expected=0;
  if(atomic_compare_exchange_strong_explicit(&s->state,&expected,1,memory_order_acquire,memory_order_relaxed)){
   se_postswap_init_locked64(s,h,runtime,rows,count);
   int ok=s->accepted>0;atomic_store_explicit(&s->state,ok?2:3,memory_order_release);
   /* The direct-call lane word snapshots this state: re-publish so a site
    * published before the swap was ready cannot serve a swap-owned root. */
   {extern void(*se64_direct_lane_publish64)(void)__attribute__((weak,visibility("default")));
    if(&se64_direct_lane_publish64&&se64_direct_lane_publish64)se64_direct_lane_publish64();}
   return ok;
  }
  if(expected==2)return 1;if(expected==3)return 0;
  sched_yield();
 }
}
static inline SeBodyEntry64 se_postswap_lookup64(const SePostSwap64*s,uint64_t target){
 size_t h=se_postswap_hash64(target);
 for(unsigned probe=0;probe<SE_POSTSWAP_SLOTS64;++probe){
  uint64_t r=atomic_load_explicit((_Atomic(uint64_t)*)&s->slots[h].root,memory_order_acquire);
  if(!r)return NULL;
  if(r==target)return s->slots[h].entry;
  h=(h+1)&(SE_POSTSWAP_SLOTS64-1u);
 }
 return NULL;
}
/* 1 = served (status in *result, exactly as the default bundle route); 0 = not served,
 * nothing touched. Never clears or sets c->error and never rewrites registers. */
static inline int se_postswap_try64(SePostSwap64*s,SeBodyBundleHandle64*h,SeCpu*c,uint64_t target,
                                    const char*runtime,
                                    const SePostSwapRow64*rows,size_t count,int*result){
 if(!c||!result||c->error||!se_postswap_mode64())return 0;
 if(!se_postswap_ready64(s,h,runtime,rows,count))return 0;
 if(target<s->lo||target>s->hi)return 0;
 SeBodyEntry64 entry=se_postswap_lookup64(s,target);
 if(!entry)return 0;
#ifdef SE64_DISPATCH_FRONT64
 /* dispatch_front64.py: the swap route publishes what it is about to invoke */
 se64_front_publish64(target,entry);
#endif
 c->rip=target;*result=SE_POSTSWAP_INVOKE64(c,entry);return 1;
}
#endif
