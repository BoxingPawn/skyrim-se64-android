/* Permanent D3D11 Map windows (SE64_D3D11_PERMANENT_WINDOWS=1) and lane-safe Map/Unmap (SE64_LANE_D3D11_MAP=1) - se64-son-parturn6.
 *
 * Default Map/Unmap publish a guest window by APPENDING a region to the shared table and revoke it by compacting the table
 * (swap-with-last); both need the exclusive turn (every lane stopped) because lanes read the table without a lock.
 * parturn5 measured Map+Unmap at ~5.9k exclusive epochs/s = the last big stop-the-world source in the Helgen world.
 *
 * Permanent-window profile: a window's table entry, once appended (first Map of that window, exclusive; at most
 * SE_D3D11_GUEST_MAP_WINDOWS = 64 times per process), is never removed again.
 *   publish  = store data (relaxed), then size (release)            [entry size was 0]
 *   revoke   = verify base/size/data/owned0, then size = 0 (release); data is NEVER cleared (no NULL deref by a racing reader)
 * A zero-size entry never matches an access (n<=size fails for n>=1), so an unmapped window still faults exactly like a removed
 * entry; the table length, entry order and every other region are unchanged, so lanes need neither the epoch writer nor a
 * count refresh.  The memory-map epoch is bumped after every swap (native-local window caches revalidate).
 *
 * Race contract (honest limit): a reader that has loaded the OLD size and loads `data` after a swap to a different native
 * pointer would use new memory with the old extent.  That needs a guest thread to touch a window address concurrently with
 * another thread Unmap/Map-ing the same window - an application data race on a D3D11 mapping, undefined on Windows too, and
 * never the owner of the mapping (the mapping thread is the one executing this code).  No host memory is freed here: the
 * native pointers stay owned by the bridge/D3D11 resource that still holds a reference.
 *
 * Callers: child_d3d11_map_{check,publish,revoke} (exclusive, turn held) and the D3D11 lane (epoch reader holding the driver's
 * bridge_lock, `se_d3d11_lane_active64` set).  A lane may only REUSE an existing zero-size entry; anything else returns an
 * error so the lane runner restores the SeCpu snapshot and the exclusive protocol redoes the call from identical state.
 */
#ifndef SE64_D3D11_LANE_MAP64_H
#define SE64_D3D11_LANE_MAP64_H
#include <stdlib.h>
#include <string.h>
#include "heap64.h"
#include "execution.h"
#include "d3d11/guest_mapping.h"
#include "livectl_switch64.h"

static int se_d3d11_pw_cache64=-1,se_lane_d3d11_map_cache64=-1;
#if defined(__aarch64__) && defined(SE64_MANAGED_BACKING64) && defined(SE64_POSTPREFIX_SWAP_DEFAULT) && !defined(SE64_NO_LOCAL_EXEC_TLS)
static __thread int se_d3d11_lane_active64 __attribute__((tls_model("local-exec"))); /* set by se_lane_d3d11_run64 around the bridge call */
#else
static __thread int se_d3d11_lane_active64; /* set by se_lane_d3d11_run64 around the bridge call */
#endif
static inline int se_d3d11_env_one64(const char*name){const char*e=getenv(name);return e&&e[0]=='1'&&!e[1];}
__attribute__((noinline, cold))
static int se_lane_d3d11_map_init64(void){
 int v=se_d3d11_env_one64("SE64_LANE_D3D11_MAP")&&!getenv("SE64_CAPTURE_INITIAL_TEXTURES");
 __atomic_store_n(&se_lane_d3d11_map_cache64,v,__ATOMIC_RELEASE);
 return v;
}
static inline __attribute__((always_inline)) int se_lane_d3d11_map_enabled64(void){
 int v=__atomic_load_n(&se_lane_d3d11_map_cache64,__ATOMIC_RELAXED);
 if(__builtin_expect(v<0,0))v=se_lane_d3d11_map_init64();
 int o=__atomic_load_n(&se64_livectl_lane_d3d11_map64,__ATOMIC_RELAXED);
 return o<0?v:o;
}
__attribute__((noinline, cold))
static int se_d3d11_pw_init64(void){
 int v=se_d3d11_env_one64("SE64_D3D11_PERMANENT_WINDOWS")||se_lane_d3d11_map_enabled64();__atomic_store_n(&se_d3d11_pw_cache64,v,__ATOMIC_RELEASE);
 return v;
}
__attribute__((noinline, cold))
static int se_d3d11_pw_slow64(int v,int o){
 if(__builtin_expect(v<0,0))v=se_d3d11_pw_init64();
 /* livectl64.h: its applier stores this pw override together with a live
  * SE64_LANE_D3D11_MAP=1, mirroring the env derivation above; like the
  * env profile it is only ever forced ON (windows appended under it must
  * keep that lifetime for the rest of the run). */
 if(__builtin_expect((o<0?v:o)!=0,0))return 1; /*ROUTEFAST:PW_CHECK*/
 return se_lane_d3d11_map_enabled64();
}
/* The lane implies the permanent-window profile: lanes must never see a compacting table. */
static inline __attribute__((always_inline)) int se_d3d11_pw_enabled64(void){
 int v=__atomic_load_n(&se_d3d11_pw_cache64,__ATOMIC_RELAXED);
 int lm=__atomic_load_n(&se_lane_d3d11_map_cache64,__ATOMIC_RELAXED);
 int o=__atomic_load_n(&se64_livectl_d3d11_pw64,__ATOMIC_RELAXED);
 int lo=__atomic_load_n(&se64_livectl_lane_d3d11_map64,__ATOMIC_RELAXED);
 /* Wave 13+49 single-branch steady-state fast path + outlined cold fallback (cuts register spills in dd_call/batch). */
 if(__builtin_expect((v|lm)==0&&(o&lo)<0,1))return 0;
 return se_d3d11_pw_slow64(v,o);
}
static inline int se_d3d11_pw_window_ok64(uint64_t guest,uint64_t bytes){
 return guest>=SE_D3D11_GUEST_MAP_BASE&&!((guest-SE_D3D11_GUEST_MAP_BASE)%SE_D3D11_GUEST_MAP_MAX_BYTES)
  &&(guest-SE_D3D11_GUEST_MAP_BASE)/SE_D3D11_GUEST_MAP_MAX_BYTES<SE_D3D11_GUEST_MAP_WINDOWS&&bytes&&bytes<=SE_D3D11_GUEST_MAP_MAX_BYTES&&guest<=UINT64_MAX-bytes;
}
static inline long se_d3d11_pw_find64(const SeHeap*h,uint64_t guest){
 size_t n=__atomic_load_n(&h->count,__ATOMIC_ACQUIRE);
 for(size_t i=h->base_count;i<n;++i)if(h->regions[i].base==guest&&!h->owned[i])return (long)i;
 return -1;
}
/* Validate the calling context. Returns the turn, sets *lane. Exclusive: the process turn is held. Lane: epoch reader, turn NOT held. */
static inline SeExecutionTurn*se_d3d11_pw_turn64(SeCpu*c,const SeExecutionTurn*owner,int*lane){
 SeExecutionTurn*t=c?c->execution_context:NULL;
 if(!t||!owner||!t->space||t->space!=owner->space)return NULL;
 *lane=se_d3d11_lane_active64;
 if(*lane)return (!t->held&&t->epoch_active)?t:NULL;
 return t->held?t:NULL;
}
static inline int se_d3d11_pw_check64(SeCpu*c,const SeExecutionTurn*owner,uint64_t guest,uint64_t bytes){
 int lane=0;SeExecutionTurn*t=se_d3d11_pw_turn64(c,owner,&lane);
 if(!t)return c?(c->error=SE_TARGET):SE_TARGET;
 if(!se_d3d11_pw_window_ok64(guest,bytes))return c->error=SE_MEMORY;
 SeHeap*h=t->space;long e=se_d3d11_pw_find64(h,guest);
 if(e>=0&&__atomic_load_n(&h->regions[e].size,__ATOMIC_ACQUIRE))return c->error=SE_MEMORY; /* still published */
 if(lane&&e<0)return c->error=SE_TARGET; /* first use of this window: appending needs the exclusive turn */
 size_t n=__atomic_load_n(&h->count,__ATOMIC_ACQUIRE);
 if(e<0&&n>=SE_HEAP_REGIONS)return c->error=SE_MEMORY;
 for(size_t i=0;i<n;++i){
  if((long)i==e)continue;
  const SeRegion*r=&h->regions[i];
  if(r->base>UINT64_MAX-r->size||(guest<r->base+r->size&&r->base<guest+bytes))return c->error=SE_MEMORY;
 }
 return SE_OK;
}
static inline int se_d3d11_pw_publish64(SeCpu*c,const SeExecutionTurn*owner,uint64_t guest,uint8_t*native,uint64_t bytes){
 int rc=se_d3d11_pw_check64(c,owner,guest,bytes);if(rc)return rc;
 if(!native)return c->error=SE_MEMORY;
 int lane=0;SeExecutionTurn*t=se_d3d11_pw_turn64(c,owner,&lane);
 SeHeap*h=t->space;long e=se_d3d11_pw_find64(h,guest);
 if(e<0){ /* exclusive only (check refused the lane): append once, the entry stays for the life of the process */
  rc=se_heap_map(c,h,guest,bytes,native,0);if(!rc)se_execution_refresh(c,t);return rc;
 }
 SeRegion*r=&h->regions[e];
 if(!lane)pthread_rwlock_wrlock(&h->regions_gate);
 __atomic_store_n(&r->data,native,__ATOMIC_RELAXED);r->writable=1;
 __atomic_store_n(&r->size,bytes,__ATOMIC_RELEASE);
 if(lane)se_mem_epoch_bump_cause64(SE_EPOCH_CAUSE_LANE);else{se_regions_unlock64(&h->regions_gate);se_execution_refresh(c,t);}
 return SE_OK;
}
/* c==NULL: provider teardown (no CPU; the embedding is single-threaded then). */
static inline int se_d3d11_pw_revoke64(SeCpu*c,const SeExecutionTurn*owner,uint64_t guest,uint8_t*native,uint64_t bytes){
 int lane=0;SeExecutionTurn*t=NULL;SeHeap*h;
 if(c){t=se_d3d11_pw_turn64(c,owner,&lane);if(!t)return c->error=SE_TARGET;h=t->space;}
 else{if(!owner||!owner->space)return SE_TARGET;h=owner->space;}
 long e=se_d3d11_pw_find64(h,guest);
 if(e<0||h->regions[e].size!=bytes||h->regions[e].data!=native)return c?(c->error=SE_TARGET):SE_TARGET;
 SeRegion*r=&h->regions[e];
 if(!lane)pthread_rwlock_wrlock(&h->regions_gate);
 __atomic_store_n(&r->size,0,__ATOMIC_RELEASE); /* data is kept: a racing reader never dereferences NULL */
 if(lane)se_mem_epoch_bump_cause64(SE_EPOCH_CAUSE_LANE);else{se_regions_unlock64(&h->regions_gate);if(c)se_execution_refresh(c,t);}
 return SE_OK;
}
#endif
