/* Win64 slim reader/writer locks, internally locked (R21 par6 step 2) with a registry-free
 * uncontended fast path (R21 srwfast1 step 2).
 *
 * FAST PATH (this step): every uncontended op runs the par6 decision body - observe
 * (word-is-truth adoption), one word transition, ONE 8-byte guest mirror store, the
 * published mirror - under ONE trylock of the SAME node gate as par6, but the node comes
 * from a per-thread direct-mapped cache: the hit path takes NO registry gate, NO hash
 * walk, NO pin/unpin pair (nodes are immortal) and allocates nothing. A busy gate means
 * another op holds the node for nanoseconds, so the fast path declines with the CPU
 * unchanged and the par6 gate path (trylock+yield loop under a held turn, the N3i law)
 * decides exactly. Releases/init broadcast IFF a condvar waiter is parked: the waiter
 * publishes its `waiting` count (seq_cst, under the node gate) before its predicate
 * re-check and keeps it published for the whole park, so a releaser holding the node gate
 * sees it whenever a waiter is parked-or-parking - no lost wakeup, Try* never blocks,
 * every stop shape (recursive acquire, non-owner release, corrupt word, guest rewrite)
 * declines to the unchanged gate path. x86 HOST inherits TSO; ARM64's LDAR/STLR cost the
 * same as plain accessors on this SoC (tso1 evidence).
 *
 * Guest word model (unchanged since the serial model, the port's declared contract for
 * code that inspects it): 8-byte guest SRWLOCK (SRWLOCK_INIT is 0), 0 free, 1 exclusive,
 * 2*n shared owners - every value the model produces appears atomically (single 8-byte
 * se_store, host atomics inside runtime.h).
 *
 * Internally locked: each guest address maps to ONE registry node (pthread mutex + condvar,
 * keyed by address, created on first use, never freed - SRW has no destroy API and no
 * CloseHandle; the guest address space is the lock lifetime, so the registry grows with a
 * rehashable hash and calloc'd overflow nodes exactly like win64.h's CS registry). The
 * node mutex serializes every word transition; node->word is the admission authority and
 * node->published mirrors the guest word (equal whenever no op is mid-flight).
 *
 * Serial (Tier-0 / serialized guest, turn held) and parallel-NT (tf context, turn lazily
 * held) share this ONE implementation: main's Tier-0 dispatch and the JobThreads' NT lanes
 * contend on the same Havoc locks through the same nodes.
 *   - uncontended op: ONE decision under the node gate with the authority kept (effect
 *     first - exactly Windows' user-mode fast path, no yield, no handoff);
 *   - contended blocking acquire: the authority is dropped BEFORE the wait (tf block
 *     protocol / se_execution_leave - never block holding the turn, the N3i law), the wait
 *     itself runs on native state only (node->word, condvar), the authority is re-taken
 *     (+ region refresh) BEFORE the decision that mutates - so every guest word access
 *     happens with a valid view, exactly like the old serial protocol;
 *   - a decision never mutates unless the caller's view is valid, so a failed re-take
 *     stops clean with nothing guest-visible changed.
 * Lock order everywhere: node gate taken only via trylock(+yield) while the turn is held
 * (gate sections are native-nanosecond regions that never need the turn, so this cannot
 * deadlock), and blocking pthread_mutex_lock/cond_wait only run with the turn released;
 * the registry gate is a leaf (create/find only).
 *
 * Windows semantics the game can observe (exactness argument, see check_turnfree64.sh S9
 * and check_srwlock64.c): exclusive admits iff free, shared admits iff not exclusively
 * held (never waits behind other shared holders), barging allowed (no fairness - Windows
 * documents none), TryAcquire never blocks and returns TRUE iff admitted immediately,
 * recursive exclusive acquire (a Windows self-deadlock) and releases by non-owners stop
 * explicitly, corrupt word shapes stop. Contended waiters block in the host (condvar)
 * exactly like Windows waiters block in the kernel, and the holder can always run.
 * The epoch lane route (lane_extra64.h) uses the same nodes: its release paths broadcast,
 * so a lane release can never lose a wakeup against an import-side waiter. */
#ifndef SE64_SRWLOCK64_H
#define SE64_SRWLOCK64_H
#include "execution.h"
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <time.h>
enum{SE_SRW_INIT64,SE_SRW_ACQUIRE_EXCLUSIVE64,SE_SRW_ACQUIRE_SHARED64,SE_SRW_TRY_EXCLUSIVE64,SE_SRW_TRY_SHARED64,SE_SRW_RELEASE_EXCLUSIVE64,SE_SRW_RELEASE_SHARED64};
enum{SE_SRW_HELD_MAX64=64,SE_SRW_NODES64=1024,SE_SRW_HASH64=2048};
/* One instance per link unit (weak, the law of runtime.h's weak TLS export / the tf block
 * protocol state): the driver is a single TU, but the extracted tf fragment and the stress
 * harness both include this header - weak definitions merge to ONE registry / ONE held-set
 * so every route (Tier-0, tf variants, lanes, harness asserts) shares the same nodes. */
__attribute__((weak)) _Thread_local uint64_t se_srw_held64[SE_SRW_HELD_MAX64];
__attribute__((weak)) _Thread_local unsigned se_srw_held_count64;
static inline int se_srw_held_index64(uint64_t address){for(unsigned i=0;i<se_srw_held_count64;++i)if(se_srw_held64[i]==address)return(int)i;return -1;}
/* Nodes containing native mutex/cond never move; the embedded prefix preserves layout,
 * later nodes are individually owned allocations (win64.h law). */
typedef struct SeSrwNode64{uint64_t address;pthread_mutex_t mutex;pthread_cond_t changed;uint64_t word,published;unsigned fresh,inflight,waiting;struct SeSrwNode64 *next;} SeSrwNode64;
#ifndef SE_SRW_CALLOC64
#define SE_SRW_CALLOC64(n,s) calloc((n),(s))
#endif
#ifndef SE_SRW_FREE64
#define SE_SRW_FREE64(p) free(p)
#endif
typedef struct{
 pthread_mutex_t gate;
 SeSrwNode64 nodes[SE_SRW_NODES64];SeSrwNode64 **overflow;unsigned over_count;
 unsigned count; /* live nodes: [0,count) -> embedded prefix then overflow slots */
 SeSrwNode64 **hash,*hash_initial[SE_SRW_HASH64];size_t hash_cap,hash_used;
}SeSrwRegistry64;
/* One registry per link unit - weak definitions above merge the driver, the extracted tf
 * fragment and the stress harness onto the same nodes. Lazy pthread_once init: no setup
 * hook - every existing caller (driver serial route, tf variants, lanes, harnesses) works
 * unchanged. */
__attribute__((weak)) SeSrwRegistry64 se_srw_registry64;
__attribute__((weak)) pthread_once_t se_srw_once_control64=PTHREAD_ONCE_INIT;
static void se_srw_registry_init64(void){
 se_srw_registry64.hash=se_srw_registry64.hash_initial;
 se_srw_registry64.hash_cap=SE_SRW_HASH64;
 pthread_mutex_init(&se_srw_registry64.gate,NULL);
}
static inline size_t se_srw_slot64(uint64_t address,size_t capacity){
 uint64_t h=address;h^=h>>33;h*=UINT64_C(0xff51afd7ed558ccd);h^=h>>33;
 return (size_t)h&(capacity-1);
}
/* registry gate held: grow the hash at 75% load (nodes are immortal, insert-only). */
static inline int se_srw_rehash_locked64(SeSrwRegistry64*r,size_t capacity){
 size_t n=capacity?capacity:r->hash_cap;
 while(r->hash_used*4>=n*3)n*=2;
 SeSrwNode64**slots=SE_SRW_CALLOC64(n,sizeof(*slots));
 if(!slots)return 0;
 for(size_t i=0;i<r->hash_cap;++i)for(SeSrwNode64*p=r->hash[i];p;){SeSrwNode64*next=p->next;size_t h=se_srw_slot64(p->address,n);p->next=slots[h];slots[h]=p;p=next;}
 if(r->hash!=r->hash_initial)SE_SRW_FREE64(r->hash);
 r->hash=slots;r->hash_cap=n;return 1;
}
/* Find-or-create the node for a guest address (registry gate, leaf). Returns 0 only on
 * allocation failure (caller fails closed). The node's word is NOT synced here: the first
 * view-valid decision (below) adopts the guest word exactly once. */
static inline SeSrwNode64*se_srw_pin64(uint64_t address){
 pthread_once(&se_srw_once_control64,se_srw_registry_init64);
 SeSrwRegistry64*r=&se_srw_registry64;
 pthread_mutex_lock(&r->gate);
 for(SeSrwNode64*p=r->hash[se_srw_slot64(address,r->hash_cap)];p;p=p->next)
  if(p->address==address){__atomic_fetch_add(&p->inflight,1,__ATOMIC_ACQ_REL);pthread_mutex_unlock(&r->gate);return p;}
 if(r->hash_used*4>=r->hash_cap*3&&!se_srw_rehash_locked64(r,0)){pthread_mutex_unlock(&r->gate);return NULL;}
 SeSrwNode64*node=NULL;
 if(r->count<SE_SRW_NODES64)node=&r->nodes[r->count];
 else{
  if(r->count-SE_SRW_NODES64==r->over_count){ /* grow the overflow block (doubling) */
   unsigned grow=r->over_count?r->over_count*2:256;
   if(grow>r->over_count+65536u)grow=r->over_count+65536u;
   SeSrwNode64**slots=SE_SRW_CALLOC64(grow,sizeof(*slots));
   if(!slots){pthread_mutex_unlock(&r->gate);return NULL;}
   if(r->over_count)memcpy(slots,r->overflow,(size_t)r->over_count*sizeof(*slots));
   SE_SRW_FREE64(r->overflow);r->overflow=slots;r->over_count=grow;
  }
  node=SE_SRW_CALLOC64(1,sizeof(*node));
  if(!node){pthread_mutex_unlock(&r->gate);return NULL;}
  r->overflow[r->count-SE_SRW_NODES64]=node;
 }
 ++r->count;node->address=address;node->fresh=1;node->word=0;node->published=0;node->inflight=1;
 if(pthread_mutex_init(&node->mutex,NULL)||pthread_cond_init(&node->changed,NULL)){
  unsigned idx=r->count-1;--r->count;
  if(idx>=SE_SRW_NODES64){SeSrwNode64*dead=r->overflow[idx-SE_SRW_NODES64];r->overflow[idx-SE_SRW_NODES64]=NULL;SE_SRW_FREE64(dead);}
  pthread_mutex_unlock(&r->gate);return NULL;}
 size_t h=se_srw_slot64(address,r->hash_cap);node->next=r->hash[h];r->hash[h]=node;++r->hash_used;
 pthread_mutex_unlock(&r->gate);return node;
}
/* Nodes are immortal (SRW has no destroy), so unpin only balances the pin count; the
 * teardown helper below is for harness hygiene (call once after every user joined). */
static inline void se_srw_unpin64(SeSrwNode64*node){__atomic_fetch_sub(&node->inflight,1,__ATOMIC_ACQ_REL);}
/* Per-thread direct-mapped node cache (R21 srwfast1): nodes are immortal, so a cached
 * pointer stays valid for the thread's lifetime and the hit path takes no registry gate,
 * no hash walk and no pin/unpin pair; the pin a miss takes is returned once the pointer
 * is cached (the cache owns that reference). Weak like the registry: the driver, the
 * extracted tf fragment and the harness merge onto the same TLS arrays. */
enum{SE_SRW_CACHE64=8};
__attribute__((weak)) _Thread_local uint64_t se_srw_cache_addr64[SE_SRW_CACHE64];
__attribute__((weak)) _Thread_local SeSrwNode64*se_srw_cache_node64[SE_SRW_CACHE64];
static inline SeSrwNode64*se_srw_node64(uint64_t address){
 unsigned slot=(unsigned)(((address>>3)*UINT64_C(0x9e3779b97f4a7c15))>>61);
 if(se_srw_cache_addr64[slot]==address&&se_srw_cache_node64[slot])return se_srw_cache_node64[slot];
 SeSrwNode64*node=se_srw_pin64(address);
 if(!node)return 0;
 se_srw_cache_addr64[slot]=address;se_srw_cache_node64[slot]=node;
 se_srw_unpin64(node);
 return node;}
static inline int se_srw_registry_destroy64(void){
 pthread_once(&se_srw_once_control64,se_srw_registry_init64); /* the gate exists even if never pinned */
 SeSrwRegistry64*r=&se_srw_registry64;pthread_mutex_lock(&r->gate);
 int rc=0;
 for(unsigned i=0;i<r->count;++i){
  SeSrwNode64*p=i<SE_SRW_NODES64?&r->nodes[i]:r->overflow[i-SE_SRW_NODES64];
  if(p->inflight)rc=EBUSY;
  if(pthread_cond_destroy(&p->changed))rc=rc?rc:EBUSY;
  if(pthread_mutex_destroy(&p->mutex))rc=rc?rc:EBUSY;
 }
 for(unsigned i=SE_SRW_NODES64;i<r->count;++i)SE_SRW_FREE64(r->overflow[i-SE_SRW_NODES64]);
 SE_SRW_FREE64(r->overflow);
 if(r->hash!=r->hash_initial)SE_SRW_FREE64(r->hash);
 r->overflow=NULL;r->hash=r->hash_initial;r->hash_cap=SE_SRW_HASH64;r->hash_used=0;r->count=0;r->over_count=0;
 pthread_mutex_unlock(&r->gate);
 if(pthread_mutex_destroy(&r->gate))rc=rc?rc:EBUSY;
 memset(se_srw_cache_addr64,0,sizeof se_srw_cache_addr64); /* callers' cache dies with the registry (harness law: destroy once, after every user joined) */
 memset(se_srw_cache_node64,0,sizeof se_srw_cache_node64);
 return rc;
}
/* gate held; the caller's region view is valid (authority held): adopt the guest word.
 * Odd values other than 1 are shapes this model never produces -> explicit stop; a guest
 * rewrite of a MODEL value wins, exactly like the old word-is-truth model. */
static inline int se_srw_observe64(SeCpu*c,SeSrwNode64*n,uint64_t address){ /* node gate held */
 uint64_t p=__atomic_load_n(&n->published,__ATOMIC_ACQUIRE); /* mirror first: a published mirror guarantees its guest store is visible to the guest load below, so a quiescent pair is never mis-adopted */
 uint64_t g=se_load(c,address,8);if(c->error)return -1;
 if(g!=p){
  if(g!=0&&g!=1&&(g&1))return c->error=SE_TARGET,-1;
  __atomic_store_n(&n->word,g,__ATOMIC_SEQ_CST);
  __atomic_store_n(&n->published,g,__ATOMIC_RELEASE);
  n->fresh=0; /* first-use sync or guest rewrite: the word is the truth */
 }
 return 0;
}
/* gate held, view valid: one full decision. Word read/verify, transition, mirror store and
 * (releases/init) the wakeup broadcast happen together. Returns 0 done, 1 wait (blocking
 * acquire only), -1 stop. *try_ok receives the TryAcquire BOOL. */
static inline int se_srw_decide64(SeCpu*c,SeSrwNode64*n,uint64_t address,unsigned op,int*try_ok){ /* node gate held */
 if(se_srw_observe64(c,n,address))return -1;
 uint64_t w=__atomic_load_n(&n->word,__ATOMIC_SEQ_CST);
 switch(op){
 case SE_SRW_INIT64:
  __atomic_store_n(&n->word,0,__ATOMIC_SEQ_CST);se_store(c,address,0,8);if(c->error)return -1;__atomic_store_n(&n->published,0,__ATOMIC_RELEASE);
  if(__atomic_load_n(&n->waiting,__ATOMIC_SEQ_CST))pthread_cond_broadcast(&n->changed);return 0;
 case SE_SRW_RELEASE_EXCLUSIVE64:{
  int i=se_srw_held_index64(address);
  if(w!=1||i<0)return c->error=SE_TARGET,-1;
  __atomic_store_n(&n->word,0,__ATOMIC_SEQ_CST);se_srw_held64[i]=se_srw_held64[--se_srw_held_count64];
  se_store(c,address,0,8);if(c->error)return -1;__atomic_store_n(&n->published,0,__ATOMIC_RELEASE);
  if(__atomic_load_n(&n->waiting,__ATOMIC_SEQ_CST))pthread_cond_broadcast(&n->changed);return 0;}
 case SE_SRW_RELEASE_SHARED64:
  if(!(w&&!(w&1)))return c->error=SE_TARGET,-1;
  __atomic_store_n(&n->word,w-2,__ATOMIC_SEQ_CST);se_store(c,address,w-2,8);if(c->error)return -1;__atomic_store_n(&n->published,w-2,__ATOMIC_RELEASE);
  if(__atomic_load_n(&n->waiting,__ATOMIC_SEQ_CST))pthread_cond_broadcast(&n->changed);return 0;
 case SE_SRW_ACQUIRE_EXCLUSIVE64:case SE_SRW_TRY_EXCLUSIVE64:
  if(se_srw_held_index64(address)>=0){if(op==SE_SRW_TRY_EXCLUSIVE64){*try_ok=0;return 0;}return c->error=SE_TARGET,-1;}
  if(!w){
   if(se_srw_held_count64==SE_SRW_HELD_MAX64)return c->error=SE_TARGET,-1;
   __atomic_store_n(&n->word,1,__ATOMIC_SEQ_CST);se_srw_held64[se_srw_held_count64++]=address;
   se_store(c,address,1,8);if(c->error)return -1;__atomic_store_n(&n->published,1,__ATOMIC_RELEASE);
   *try_ok=1;return 0;}
  if(op==SE_SRW_TRY_EXCLUSIVE64){*try_ok=0;return 0;}
  return 1;
 case SE_SRW_ACQUIRE_SHARED64:case SE_SRW_TRY_SHARED64:
  if(w==1&&se_srw_held_index64(address)>=0){if(op==SE_SRW_TRY_SHARED64){*try_ok=0;return 0;}return c->error=SE_TARGET,-1;}
  if(w!=1){
   if(w>UINT64_MAX-2)return c->error=SE_TARGET,-1;
   __atomic_store_n(&n->word,w+2,__ATOMIC_SEQ_CST);se_store(c,address,w+2,8);if(c->error)return -1;__atomic_store_n(&n->published,w+2,__ATOMIC_RELEASE);
   *try_ok=1;return 0;}
  if(op==SE_SRW_TRY_SHARED64){*try_ok=0;return 0;}
  return 1;
 }
 return c->error=SE_TARGET,-1;
}
/* wait predicate on native state (the dropped-authority wait touches nothing guest). */
static inline int se_srw_contended64(const SeSrwNode64*n,unsigned op){
 uint64_t w=__atomic_load_n(&n->word,__ATOMIC_SEQ_CST);
 return op==SE_SRW_ACQUIRE_EXCLUSIVE64?w!=0:w==1;
}
/* Registry-free uncontended fast path (R21 srwfast1 step 2): ONE trylock of the SAME
 * node gate, then the par6 decision body verbatim (its release/init broadcast is
 * waiter-conditional: under the gate, a parked-or-parking waiter has already published
 * `waiting`, so the broadcast fires exactly when it must - no lost wakeup). A busy gate,
 * a contended shape or a stop declines with NOTHING changed (no guest byte, no TLS held
 * entry, no node field) and the par6 gate path below decides/stops/blocks exactly; the
 * stop verdict (-1) propagates without se_crt_return, the gate path's own protocol.
 * Returns 0 = done (se_crt_return already run, c->error==0), 1 = decline, -1 = stop. */
static inline int se_srw_fast64(SeCpu*c,SeSrwNode64*n,uint64_t address,unsigned op){
 if(op==SE_SRW_ACQUIRE_EXCLUSIVE64||op==SE_SRW_TRY_EXCLUSIVE64){
  if(se_srw_held_index64(address)>=0){ /* recursive: Try answers FALSE now, Acquire stops in the gate path */
   if(op==SE_SRW_TRY_EXCLUSIVE64)return se_crt_return(c,0)?-1:0;
   return 1;}
 }
 if(op==SE_SRW_ACQUIRE_SHARED64||op==SE_SRW_TRY_SHARED64){
  if(se_srw_held_index64(address)>=0&&__atomic_load_n(&n->word,__ATOMIC_SEQ_CST)==1){
   if(op==SE_SRW_TRY_SHARED64)return se_crt_return(c,0)?-1:0; /* shared under own exclusive */
   return 1;}
 }
 if(pthread_mutex_trylock(&n->mutex)!=0)return 1; /* busy for nanoseconds: the gate path spins */
 int try_ok=0;
 int verdict=se_srw_decide64(c,n,address,op,&try_ok);
 pthread_mutex_unlock(&n->mutex);
 if(verdict==0)return se_crt_return(c,(op==SE_SRW_TRY_EXCLUSIVE64||op==SE_SRW_TRY_SHARED64)?try_ok:0)?-1:0;
 if(verdict==-1)return -1; /* stop: nothing guest-visible changed, no se_crt_return */
 return 1; /* contended (blocking acquire) or a re-decide shape: the gate path */
}
/* drop / re-take the caller's authority around the blocking wait.
 * tf: the block protocol (a lazily-held turn dropped for the wait, re-taken after; the
 *     0-return of block64 keeps every serial/call-out caller on its original protocol).
 * serial: se_execution_leave/enter (the old model's contended protocol), refresh after. */
static inline int se_srw_authority_drop64(SeCpu*c,SeExecutionTurn*turn,int tf,int*dropped){
 *dropped=0;
 if(tf){*dropped=se64_nt_tf_block64(c);return 0;}
 return se_execution_leave(turn)?-1:0;
}
static inline int se_srw_authority_take64(SeCpu*c,SeExecutionTurn*turn,int tf,int dropped){
 if(tf){
  if(se64_nt_tf_unblock_lazy64(c,&dropped))return -1;
  if(dropped)se_execution_refresh(c,turn); /* re-held only (turn4 'u' skip clears dropped) */
  return 0;
 }
 if(se_execution_enter(turn))return -1;
 se_execution_refresh(c,turn);
 return 0;
}
/* The unified SRW entry: serial Tier-0 dispatch and the NT tf variants both land here. */
static inline int se_srwlock_import64(SeCpu*c,SeExecutionTurn*turn,unsigned op){
 uint64_t address=se_winarg(c,0);if(c->error)return c->error;
 int tf=se64_nt_tf_ctx64(c);
 if(!turn||(!tf&&!turn->held)||(tf&&!turn->process)||!address||(address&7)||op>SE_SRW_RELEASE_SHARED64)return c->error=SE_TARGET;
 if(!se_crt_ptr_fast64(c,c->r[4],8,0))return c->error; /* return slot readable before any change */
 SeSrwNode64*node=se_srw_node64(address); /* per-thread cache hit: no registry gate, no pin pair */
 if(!node)return c->error=SE_TARGET;
 int fast=se_srw_fast64(c,node,address,op); /* registry-free uncontended fast path */
 if(fast==0)return SE_OK;
 if(fast<0)return c->error?c->error:SE_TARGET;
 int try_ok=0,rc;
 for(;;){
  /* decision attempt with the authority (and the view) kept. Gate sections are
   * native-nanosecond regions that never need the turn, so trylock(+yield) converges and
   * never blocks on the gate under a held turn (N3i law). */
  for(;;){if(pthread_mutex_trylock(&node->mutex)==0)break;sched_yield();}
  int verdict=se_srw_decide64(c,node,address,op,&try_ok);
  pthread_mutex_unlock(&node->mutex);
  if(verdict==-1){rc=c->error?c->error:SE_TARGET;break;}
  if(verdict==0){rc=se_crt_return(c,(op==SE_SRW_TRY_EXCLUSIVE64||op==SE_SRW_TRY_SHARED64)?try_ok:0);break;}
  /* contended blocking acquire: wait WITHOUT the authority, then re-decide with it. */
  int dropped=0;
  if(se_srw_authority_drop64(c,turn,tf,&dropped)){rc=c->error?c->error:SE_TARGET;break;}
  if(pthread_mutex_lock(&node->mutex)){
   (void)se_srw_authority_take64(c,turn,tf,dropped);
   rc=c->error?c->error:SE_TARGET;break;
  }
  __atomic_fetch_add(&node->waiting,1,__ATOMIC_SEQ_CST); /* published under the node gate for the whole park: any releaser holding the gate sees it before its broadcast decision - no lost wakeup */
  while(se_srw_contended64(node,op))pthread_cond_wait(&node->changed,&node->mutex);
  __atomic_fetch_sub(&node->waiting,1,__ATOMIC_SEQ_CST);
  pthread_mutex_unlock(&node->mutex);
  if(se_srw_authority_take64(c,turn,tf,dropped)){rc=c->error?c->error:SE_TARGET;break;}
  /* nothing guest-visible changed while dropped: a clean stop, or the re-decide above */
 }
 return rc;
}
/* Epoch-lane fast path (lane_extra64.h): the SAME registry nodes and the SAME node gate
 * as the import route, through the registry-free fast path (per-thread cache, ONE gate
 * trylock, the par6 decision body; its release/init broadcast is waiter-conditional, so a
 * lane release can never lose a wakeup against an import-side waiter). Never blocks: a
 * busy gate, any non-admit state or a shape the model never produces declines with the
 * CPU unchanged. Returns 0 = done (se_crt_return already run), 1 = decline. */
static inline int se_srw_lane_op64(SeCpu*c,SeSrwNode64*node,uint64_t address,unsigned op){
 if(se_srw_fast64(c,node,address,op)==0)return 0;
 c->error=0; /* any decline (busy gate, stop shape, contended, bad view) leaves the CPU unchanged */
 return 1;
}
#endif
